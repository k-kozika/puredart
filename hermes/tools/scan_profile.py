#!/usr/bin/env python3
"""Report ARM64 Hermes dispatch and Ret evidence without ELF symbols or DWARF."""

import argparse
from collections import defaultdict
import json
from pathlib import Path
import shutil
import struct
import sys
import tempfile
from zipfile import BadZipFile, ZipFile

from profile_fields import PROFILE_FIELDS, profile_header
from runtime_profile import COMPLETE_VERSIONS, resolve_profile
from toolchains import format_pins

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from elftools.common.exceptions import ELFError
from elftools.elf.relocation import RelrRelocationTable
from hooktools.elf import ElfImage


def hbc_version(file):
    data = file.read(12)
    if len(data) != 12 or data[:8] != bytes.fromhex("c61fbc03c103191f"):
        raise ValueError("invalid HBC header")
    return int.from_bytes(data[8:], "little")


class PackedRelocations:
    """Android APS2 SLEB128 RELA groups, as emitted by LLD."""

    def __init__(self, data):
        if not data.startswith(b"APS2"):
            raise ValueError("invalid Android packed relocation header")
        self.data = data
        self.pos = 4

    def read(self):
        value = 0
        for shift in range(0, 64, 7):
            if self.pos == len(self.data):
                break
            byte = self.data[self.pos]
            self.pos += 1
            value |= (byte & 127) << shift
            if not byte & 128:
                if byte & 64:
                    value -= 1 << (shift + 7)
                if -(1 << 63) <= value < 1 << 63:
                    return value
                break
        raise ValueError("truncated or oversized APS2 relocation integer")

    def entries(self, limit):
        remaining, offset = self.read(), self.read()
        if not 0 <= remaining <= limit:
            raise ValueError("invalid APS2 relocation count")
        addend = 0
        while remaining:
            size, flags = self.read(), self.read()
            if not 0 < size <= remaining or not 0 <= flags <= 15:
                raise ValueError("invalid APS2 relocation group")
            if flags & 4 and not flags & 8:
                raise ValueError("APS2 group has an addend delta without addends")
            grouped_info, grouped_offset = flags & 1, flags & 2
            grouped_addend, has_addend = flags & 4, flags & 8
            delta = self.read() if grouped_offset else None
            info = self.read() if grouped_info else None
            change = self.read() if grouped_addend else None
            if not has_addend:
                addend = 0
            for _ in range(size):
                offset += delta if grouped_offset else self.read()
                relocation = info if grouped_info else self.read()
                if has_addend:
                    addend += change if grouped_addend else self.read()
                yield offset, relocation, addend
            remaining -= size
        if self.pos != len(self.data):
            raise ValueError("trailing data in APS2 relocations")


def relative_relocations(image):
    dynamic = [s for s in image.elf.iter_segments() if s["p_type"] == "PT_DYNAMIC"]
    if len(dynamic) != 1:
        raise ValueError("expected one PT_DYNAMIC segment")
    dynamic = dynamic[0]
    tags = {tag.entry["d_tag"]: tag.entry["d_val"] for tag in dynamic.iter_tags()}
    if "DT_ANDROID_REL" in tags:
        raise ValueError("expected ARM64 RELA addends, found packed REL relocations")
    tables = dynamic.get_relocation_tables()

    def table_offset(name, size):
        offsets = list(image.elf.address_offsets(tags[name], size))
        if len(offsets) != 1:
            raise ValueError(f"{name} is outside a unique file-backed segment")
        return offsets[0]

    relative = {}

    def record(address, target):
        if address in relative:
            raise ValueError(f"duplicate relative relocation at {address:#x}")
        relative[address] = target

    if "RELA" in tables:
        for row in tables["RELA"].iter_relocations():
            if row["r_info_type"] == 1027 and row["r_info_sym"] == 0:
                record(row["r_offset"], row["r_addend"])
    if "DT_ANDROID_RELA" in tags:
        size = tags.get("DT_ANDROID_RELASZ", 0)
        image.elf.stream.seek(table_offset("DT_ANDROID_RELA", size))
        packed = PackedRelocations(image.elf.stream.read(size))
        limit = (
            sum(
                s["p_memsz"]
                for s in image.elf.iter_segments()
                if s["p_type"] == "PT_LOAD"
            )
            // 8
        )
        for address, info, addend in packed.entries(limit):
            if info == 1027:  # R_AARCH64_RELATIVE with symbol index zero.
                record(address, addend)

    relr = tables.get("RELR")
    if "DT_ANDROID_RELR" in tags:
        if relr:
            raise ValueError("ELF declares both standard and Android RELR tables")
        size = tags.get("DT_ANDROID_RELRSZ", 0)
        ent = tags.get("DT_ANDROID_RELRENT", 0)
        if ent != 8 or size % ent:
            raise ValueError("invalid ARM64 Android RELR entry size")
        relr = RelrRelocationTable(
            image.elf, table_offset("DT_ANDROID_RELR", size), size, ent
        )
    if relr:
        for row in relr.iter_relocations():
            address = row["r_offset"]
            record(address, image.word(address, 8))
    return relative


def address_references(words, start, pages):
    for i, instruction in enumerate(words):
        opcode = instruction & 0x9F000000
        if opcode not in (0x10000000, 0x90000000):
            continue
        imm = ((instruction >> 5) & 0x7FFFF) << 2 | (instruction >> 29) & 3
        if imm & (1 << 20):
            imm -= 1 << 21
        pc = start + i * 4
        register = instruction & 31
        if register == 31:
            continue
        if opcode == 0x10000000:  # ADR
            address = pc + imm
            if (address & ~4095) in pages:
                yield address, pc, register, i
        elif i + 1 < len(words):
            page = (pc & ~4095) + (imm << 12)
            add = words[i + 1]
            # Adjacent ADD (immediate, no shift), sourced from the ADRP result.
            if page in pages and add & 0xFFC003E0 == (0x91000000 | (register << 5)):
                yield page + ((add >> 10) & 4095), pc, add & 31, i + 1


def indexed_load(instruction):
    # LDR Xt,[Xn,Xm,LSL #3] or LDR Xt,[Xn,Wm,UXTW #3].
    if instruction & 0xFFE0FC00 in (0xF8607800, 0xF8605800):
        return ((instruction >> 5) & 31, (instruction >> 16) & 31, instruction & 31)
    return None


def dispatch_use(words, use, table_register):
    # Trace an opcode byte through the table load to a branch in the same
    # straight-line block. Unsupported intervening instructions end the search.
    for i in range(use + 1, min(use + 9, len(words) - 1)):
        word = words[i]
        load = indexed_load(word)
        if load and load[0] == table_register and 31 not in load:
            _, index, target = load
            for before in reversed(words[use + 1 : i]):
                if (before & 31) == index and is_byte_load(before):
                    for j in range(i + 1, min(i + 9, len(words))):
                        if words[j] == (0xD61F0000 | (target << 5)):
                            return i, j
                        if not preserves_register(words[j], target):
                            break
                    break
                if not preserves_register(before, index):
                    break
        if not preserves_register(word, table_register):
            break
    return None


def is_byte_load(word):
    return word & 0xFFC00000 == 0x39400000 or word & 0xFFE00C00 in (
        0x38400400,
        0x38400C00,
    )


def preserves_register(word, register):
    # Common straight-line AArch64 loads, stores and arithmetic used here.
    # Reject unknown instructions, register writeback and changes of control flow.
    if word == 0xD503201F:  # NOP
        return True
    if word & 0x3B000000 == 0x39000000 and not word & (1 << 26):
        return not word & (3 << 22) or (word & 31) != register
    if word & 0x3B200C00 == 0x38000000 and not word & (1 << 26):
        return not word & (3 << 22) or (word & 31) != register
    if word & 0x3B800000 == 0x29000000 and not word & (1 << 26):
        return not word & (1 << 22) or register not in (word & 31, (word >> 10) & 31)
    if word & 0x7F000000 in (0x11000000, 0x51000000):
        return (word & 31) != register
    # MOV (register alias) and MOVN/MOVZ/MOVK.
    if word & 0x7FE0FFE0 == 0x2A0003E0 or word & 0x7F800000 in (
        0x12800000,
        0x52800000,
        0x72800000,
    ):
        return (word & 31) != register
    # LDRB (immediate, pre/post increment), common in opcode dispatch.
    if word & 0xFFE00C00 in (0x38400400, 0x38400C00):
        return register not in (word & 31, (word >> 5) & 31)
    return False


def ret_loads(words, first, stop):
    matches = []
    for operand in range(first, min(stop, first + 48)):
        word = words[operand]
        if word & 0xFFFFFC00 != 0x39400400:  # LDRB Windex,[Xip,#1]
            continue
        index, ip = word & 31, (word >> 5) & 31
        if 31 in (index, ip) or index == ip:
            continue
        for at in range(operand + 1, min(stop, operand + 9)):
            load = indexed_load(words[at])
            if load and load[1] == index:
                frame, _, result = load
                if 31 not in (frame, result) and frame not in (ip, index):
                    if all(
                        preserves_register(w, frame) for w in words[operand + 1 : at]
                    ):
                        matches.append((operand, at, ip, frame, result))
                break
            if not all(preserves_register(words[at], reg) for reg in (index, ip)):
                break
    return matches


def scan(path, version, *, complete=False):
    pin = format_pins().get(version)
    if pin is None:
        raise ValueError(f"unsupported HBC version {version}")
    count = pin["opcode_count"] + 1  # Hermes includes a final case__last entry.
    ret_opcode = pin["ret_opcode"]

    with ElfImage(path, read_symbols=False) as image:
        elf = image.elf
        if (
            elf.elfclass != 64
            or not elf.little_endian
            or elf["e_type"] != "ET_DYN"
            or elf["e_machine"] != "EM_AARCH64"
        ):
            raise ValueError("expected a little-endian ARM64 shared ELF")
        build_id = image.build_id
        code = [
            (
                seg["p_vaddr"],
                tuple(
                    w
                    for (w,) in struct.iter_unpack(
                        "<I", seg.data()[: seg["p_filesz"] & ~3]
                    )
                ),
            )
            for seg in elf.iter_segments()
            if seg["p_type"] == "PT_LOAD" and seg["p_flags"] & 1
        ]
        data_segments = [
            (seg["p_vaddr"], seg["p_vaddr"] + seg["p_filesz"])
            for seg in elf.iter_segments()
            if seg["p_type"] == "PT_LOAD" and not seg["p_flags"] & 1
        ]
        relative = relative_relocations(image)

    def code_location(address):
        if address % 4 == 0:
            for start, words in code:
                if start <= address < start + 4 * len(words):
                    return start, words
        return None

    # Mark possible table starts using complete windows of consecutive code
    # pointers. A later address reference and dispatch use disambiguate windows
    # when more than one table is stored in the same relocation run.
    pointers = {
        address: target
        for address, target in relative.items()
        if address % 8 == 0 and code_location(target) is not None
    }
    starts = set()
    run = 0
    previous = None
    for address in sorted(pointers):
        run = run + 1 if previous is not None and address == previous + 8 else 1
        previous = address
        if run >= count:
            table = address - 8 * (count - 1)
            if any(lo <= table and address + 8 <= hi for lo, hi in data_segments):
                starts.add(table)

    pages = {start & ~4095 for start in starts}
    references = defaultdict(list)
    materialized = set()
    for start, words in code:
        for table, pc, reg, ref in address_references(words, start, pages):
            if table in pointers and reg != 31:
                materialized.add(table)
            if table not in starts or reg == 31:
                continue
            use = dispatch_use(words, ref, reg)
            if use is not None:
                load, branch = use
                references[table].append((pc, start + 4 * load, start + 4 * branch))

    candidates = []
    rejected = []
    for table, refs in sorted(references.items()):
        end_of_table = table + 8 * count
        if end_of_table in pointers and end_of_table not in materialized:
            rejected.append(
                {
                    "dispatch_table_rva": table,
                    "reason": "relocated code pointers continue past the expected table length",
                }
            )
            continue
        targets = [pointers[table + 8 * i] for i in range(count)]
        if len(set(targets)) < count // 2:
            continue  # Allow merged handlers but reject highly repetitive data.
        ret = targets[ret_opcode]
        start, words = code_location(ret)
        if any(code_location(target)[0] != start for target in targets):
            continue
        refs = [
            (pc, load, br)
            for pc, load, br in refs
            if min(targets) - 4096 <= pc <= max(targets)
        ]
        if not refs:
            continue
        end = min((t for t in targets if t > ret), default=start + 4 * len(words))
        evidence = ret_loads(words, (ret - start) // 4, (end - start) // 4)
        candidate = {
            "dispatch_table_rva": table,
            "ret_handler_rva": ret,
            "dispatch_references": [
                {"address_rva": pc, "load_rva": load, "branch_rva": br}
                for pc, load, br in refs
            ],
            "ret_load_candidates": [
                {
                    "operand_load_rva": start + 4 * operand,
                    "value_load_rva": start + 4 * load,
                    "ip_register_at_load": ip,
                    "frame_register_at_load": frame,
                    "value_register": result,
                }
                for operand, load, ip, frame, result in evidence
            ],
            "ret_status": (
                "matched"
                if len(evidence) == 1
                else "ambiguous"
                if evidence
                else "unsupported instruction sequence"
            ),
        }
        candidates.append(candidate)

    observed = {"build_id", "hbc_version"}
    if len(candidates) > 1:
        status = "ambiguous"
        diagnostic = "multiple dispatch tables passed the instruction checks"
    elif not candidates:
        status = "unresolved"
        diagnostic = (
            "no relocated pointer window of the expected length"
            if not starts
            else "no pointer window with the expected dispatch sequence and table bounds"
        )
    elif candidates[0]["ret_status"] != "matched":
        status = "unresolved"
        diagnostic = "Ret operand analysis: " + candidates[0]["ret_status"]
    else:
        status = "candidate"
        diagnostic = "one table and Ret sequence matched"
        observed.update(("dispatch_table_rva", "ret_handler_rva"))
    report = {
        "status": status,
        "diagnostic": diagnostic,
        "build_id": build_id,
        "hbc_version": version,
        "opcode_count": count - 1,
        "ret_opcode": ret_opcode,
        "pointer_table_windows": len(starts),
        "candidates": candidates,
        "rejected_tables": rejected,
        "unverified_profile_fields": [
            key for key in PROFILE_FIELDS if key not in observed
        ],
    }
    if complete:
        try:
            report["profile"], report["profile_evidence"] = resolve_profile(
                report, code, relative, pin
            )
            report["unverified_profile_fields"] = []
        except ValueError as error:
            report["profile_error"] = str(error)
    return report


def scan_complete_elf(path):
    reports = [scan(path, version, complete=True) for version in COMPLETE_VERSIONS]
    matching = [report for report in reports if "profile" in report]
    if len(matching) == 1:
        return matching[0]
    return {
        "status": "ambiguous" if matching else "unresolved",
        "profile_error": "expected exactly one complete profile",
        "version_reports": reports,
    }


def scan_apk(path, elf_entry, hbc_entry, *, complete=False):
    with ZipFile(path) as apk:
        if elf_entry is None:
            entries = [
                name
                for name in apk.namelist()
                if name
                in ("lib/arm64-v8a/libhermes.so", "lib/arm64-v8a/libhermesvm.so")
            ]
            if len(entries) != 1:
                raise ValueError(
                    "expected one ARM64 Hermes library, or supply --elf-entry"
                )
            elf_entry = entries[0]
        hbc_entry = hbc_entry or "assets/index.android.bundle"
        for name in (elf_entry, hbc_entry):
            if apk.namelist().count(name) != 1:
                raise ValueError(f"missing or ambiguous APK entry {name}")
        with apk.open(hbc_entry) as bundle:
            version = hbc_version(bundle)
        with tempfile.TemporaryDirectory() as work:
            elf_path = Path(work) / "hermes.so"
            with apk.open(elf_entry) as src, elf_path.open("wb") as dst:
                shutil.copyfileobj(src, dst)
            return scan(elf_path, version, complete=complete)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("input", type=Path)
    version = p.add_mutually_exclusive_group()
    version.add_argument("--version", type=int, choices=list(format_pins()))
    version.add_argument(
        "--hbc", type=Path, help="standalone HBC bundle paired with the ELF"
    )
    p.add_argument("--elf-entry", help="override the ELF entry in the APK")
    p.add_argument(
        "--hbc-entry", help="override assets/index.android.bundle in the APK"
    )
    p.add_argument(
        "--emit-profile",
        type=Path,
        metavar="OUTPUT.json",
        help="require a complete profile and write JSON and a C++ header",
    )
    p.add_argument(
        "--require-dispatch",
        action="store_true",
        help="require the verified before/skip and property-dispatch layout",
    )
    args = p.parse_args()
    output = args.emit_profile
    if args.require_dispatch and output is None:
        p.error("--require-dispatch requires --emit-profile")
    if output is not None:
        if output.suffix != ".json":
            p.error("--emit-profile requires a .json path")
        inputs = {path.resolve() for path in (args.input, args.hbc) if path}
        if inputs.intersection((output.resolve(), output.with_suffix(".h").resolve())):
            p.error("profile output must not overwrite the ELF, APK or HBC input")
    try:
        if args.input.suffix.lower() == ".apk":
            if args.version or args.hbc:
                p.error("APK input uses the HBC header inside the APK")
            report = scan_apk(
                args.input, args.elf_entry, args.hbc_entry, complete=output is not None
            )
        else:
            if args.elf_entry or args.hbc_entry:
                p.error("APK entry options require APK input")
            if output is None and not (args.version or args.hbc):
                p.error("ELF input requires --version, --hbc or --emit-profile")
            version = args.version
            if args.hbc:
                with args.hbc.open("rb") as bundle:
                    version = hbc_version(bundle)
            report = (
                scan_complete_elf(args.input)
                if version is None
                else scan(args.input, version, complete=output is not None)
            )
        if args.require_dispatch and "profile" in report and "dispatch" not in report["profile"]:
            report["profile_error"] = report["profile_evidence"].get(
                "dispatch_unverified", "extended dispatch layout is unverified"
            )
            del report["profile"]
        if output is not None and "profile" in report:
            profile = report["profile"]
            output.with_suffix(".h").write_text(
                profile_header(profile, "generated_profile")
            )
            output.write_text(json.dumps(profile, indent=2) + "\n")
    except (
        OSError,
        ELFError,
        ValueError,
        BadZipFile,
        struct.error,
        StopIteration,
    ) as error:
        p.exit(1, f"{p.prog}: {error}\n")
    print(json.dumps(report, indent=2))
    if output is not None:
        return 0 if "profile" in report else 1
    return 0 if report["status"] == "candidate" else 1


if __name__ == "__main__":
    sys.exit(main())
