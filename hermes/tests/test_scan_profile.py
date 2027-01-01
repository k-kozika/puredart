import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
sys.path.insert(0, str(TOOLS))
from profile_fields import validate_profile
from runtime_profile import branch_target, dispatch_layout, fingerprint
from scan_profile import ElfImage, format_pins, scan
from toolchains import toolchain


def fixture_assembly(version, *, tables=1, clobber=False):
    pin = format_pins()[version]
    ret = pin["ret_opcode"]
    count = pin["opcode_count"] + 1
    lines = []
    for i in range(tables):
        table = f"table_{i}"
        lines.extend(
            [
                ".text",
                f"adrp x24, {table}",
                f"add x24, x24, :lo12:{table}",
                "ldrb w8, [x26]",
                "mov x23, x24",
                "ldr x8, [x24, x8, lsl #3]",
                "mov x22, x26",
                "br x8",
            ]
        )
        handlers = []
        for slot in range(count):
            handler = f"handler_{i}_{slot}"
            handlers.append(handler)
            lines.append(handler + ":")
            if slot == ret:
                lines.extend(
                    [
                        "ldrb w8, [x26, #1]",
                        "mov w8, #5" if clobber else "sub x9, x20, #8",
                        "ldp x27, x22, [x20, #-32]",
                        "ldr x23, [x20, w8, uxtw #3]",
                    ]
                )
            lines.append("ret")
        lines.extend(['.section .data.rel.ro,"aw",%progbits', ".balign 8", table + ":"])
        lines.extend(f".xword {handler}" for handler in handlers)
    return "\n".join(lines) + "\n"


class FingerprintTests(unittest.TestCase):
    def test_external_addresses_are_normalized(self):
        a = (0x94000040, 0x90000004, 0x91000484, 0xD65F03C0)
        b = (0x94000140, 0xB0000004, 0x91001484, 0xD65F03C0)
        self.assertEqual(fingerprint(a), fingerprint(b))
        self.assertNotEqual(branch_target(0x1000, a[0]), branch_target(0x1000, b[0]))

    def test_internal_control_flow_and_field_offsets_are_preserved(self):
        body = (0x14000002, 0xF9400C20, 0xD65F03C0)
        self.assertNotEqual(fingerprint(body), fingerprint((0x14000001, *body[1:])))
        self.assertNotEqual(
            fingerprint(body), fingerprint((body[0], 0xF9401020, body[2]))
        )

    def test_extended_dispatch_requires_constructor_and_runtime_evidence(self):
        # Real instruction shapes from the stock HBC 99 interpreter.
        ret = (0x39400728, 0xD1002389, 0xF8687B97, 0xA97E239B,
               0xF9002A69, 0xF85F0389, 0xF9003669)
        target = (0x39400728, 0xF85C8389, 0xF8287B89)
        image = {0x1000: ret + (0xD503201F,) * 13,
                 0x2000: target + (0xD503201F,) * 9, 0x3000: (0xD61F0100,)}
        pin = {"get_new_target_opcode": 0, "opcode_count": 2}
        relative = {0x4000: 0x2000, 0x4008: 0x1000}
        candidate = {"dispatch_references": [{"branch_rva": 0x3000}]}
        profile = {"dispatch_table_rva": 0x4000, "ret_handler_rva": 0x1000,
                   "ip_register": 25, "frame_register": 28, "closure_offset": -64,
                   "arguments": {"count_offset": -48, "this_offset": -72}}

        def read(address, count):
            return image.get(address, ())[:count]

        original, _ = dispatch_layout(read, relative, pin, candidate, profile)
        self.assertEqual(original["runtime_register"], 19)
        self.assertEqual(original["new_target_offset"], -56)
        for address, index, replacement, diagnostic in (
            (0x2000, 1, 0xF85C0389, "constructor slot"),
            (0x1000, 6, 0xF9003649, "Runtime register"),
            (0x3000, 0, 0xD61F0120, "branch register"),
        ):
            with self.subTest(address=address):
                words = image[address]
                image[address] = words[:index] + (replacement,) + words[index + 1:]
                with self.assertRaisesRegex(ValueError, diagnostic):
                    dispatch_layout(read, relative, pin, candidate, profile)
                image[address] = words


@unittest.skipUnless(
    all(shutil.which(tool) for tool in ("clang", "ld.lld", "llvm-strip")),
    "requires clang, ld.lld and llvm-strip",
)
class StrippedElfTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.work = Path(work.name)

    def build(self, version, *, packed="none", page_size=4096, **options):
        source = self.work / "fixture.S"
        source.write_text(fixture_assembly(version, **options))
        debug = self.work / "debug.so"
        stripped = self.work / "stripped.so"
        subprocess.run(
            [
                "clang",
                "--target=aarch64-linux-android24",
                "-fuse-ld=lld",
                "-nostdlib",
                "-shared",
                "-g",
                f"-Wl,--build-id,--pack-dyn-relocs={packed},-z,max-page-size={page_size}",
                str(source),
                "-o",
                str(debug),
            ],
            check=True,
        )
        subprocess.run(["llvm-strip", "--strip-all", "-o", stripped, debug], check=True)
        with ElfImage(stripped, read_symbols=False) as image:
            self.assertIsNone(image.elf.get_section_by_name(".symtab"))
            self.assertIsNone(image.elf.get_section_by_name(".debug_info"))
        return debug, stripped

    def test_addresses_match_unstripped_symbols(self):
        for version in format_pins():
            for packed, page_size in [
                ("none", 4096),
                ("relr", 16384),
                ("android", 4096),
                ("android+relr", 16384),
            ]:
                with self.subTest(version=version, packed=packed):
                    debug, stripped = self.build(
                        version, packed=packed, page_size=page_size
                    )
                    report = scan(stripped, version)
                    self.assertEqual(report["status"], "candidate")
                    [candidate] = report["candidates"]
                    with ElfImage(debug) as oracle:
                        table = oracle.symbol("table_0")
                        ret = oracle.symbol(
                            f"handler_0_{format_pins()[version]['ret_opcode']}"
                        )
                        self.assertEqual(report["build_id"], oracle.build_id)
                        self.assertEqual(candidate["dispatch_table_rva"], table)
                        self.assertEqual(candidate["ret_handler_rva"], ret)
                    [ret_load] = candidate["ret_load_candidates"]
                    self.assertEqual(ret_load["ip_register_at_load"], 26)
                    self.assertEqual(ret_load["frame_register_at_load"], 20)
                    self.assertEqual(ret_load["value_register"], 23)

    @unittest.skipUnless(shutil.which("llvm-objcopy"), "requires llvm-objcopy")
    def test_sectionless_elf_has_same_evidence(self):
        for packed in ("none", "relr", "android"):
            with self.subTest(packed=packed):
                _, stripped = self.build(99, packed=packed)
                sectionless = self.work / "sectionless.so"
                subprocess.run(
                    ["llvm-objcopy", "--strip-sections", stripped, sectionless],
                    check=True,
                )
                with ElfImage(sectionless, read_symbols=False) as image:
                    self.assertEqual(image.elf.num_sections(), 0)
                self.assertEqual(scan(sectionless, 99), scan(stripped, 99))

    def test_ambiguous_tables(self):
        _, stripped = self.build(99, tables=2)
        report = scan(stripped, 99)
        self.assertEqual(report["status"], "ambiguous")
        self.assertEqual(len(report["candidates"]), 2)

    def test_ret_operand_clobber(self):
        _, stripped = self.build(99, clobber=True)
        report = scan(stripped, 99)
        self.assertEqual(report["status"], "unresolved")
        [candidate] = report["candidates"]
        self.assertEqual(candidate["ret_status"], "unsupported instruction sequence")

    def test_wrong_version(self):
        _, stripped = self.build(99)
        report = scan(stripped, 98)
        self.assertEqual(report["status"], "unresolved")
        self.assertFalse(report["candidates"])
        self.assertIn("expected table length", report["rejected_tables"][0]["reason"])

    def test_incomplete_profile_preserves_outputs(self):
        _, stripped = self.build(99)
        output = self.work / "profile.json"
        output.write_text("previous JSON")
        output.with_suffix(".h").write_text("previous header")
        result = subprocess.run(
            [
                sys.executable,
                TOOLS / "scan_profile.py",
                stripped,
                "--version",
                "99",
                "--emit-profile",
                output,
            ],
            capture_output=True,
            text=True,
        )
        report = json.loads(result.stdout)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(report["status"], "candidate")
        self.assertIn("profile_error", report)
        self.assertNotIn("profile", report)
        self.assertEqual(output.read_text(), "previous JSON")
        self.assertEqual(output.with_suffix(".h").read_text(), "previous header")

    def test_apk_cli_is_read_only(self):
        _, stripped = self.build(99)
        apk = self.work / "fixture.apk"
        hbc = ROOT / "tests/fixtures/v99.hbc"
        with ZipFile(apk, "w") as zip_file:
            zip_file.write(stripped, "lib/arm64-v8a/libhermesvm.so")
            zip_file.write(hbc, "assets/index.android.bundle")
        before = apk.read_bytes()
        result = subprocess.run(
            [sys.executable, TOOLS / "scan_profile.py", apk],
            capture_output=True,
            text=True,
            check=True,
        )
        report = json.loads(result.stdout)
        self.assertEqual(report["status"], "candidate")
        self.assertEqual(report["hbc_version"], 99)
        self.assertEqual(apk.read_bytes(), before)

    def legacy_vm(self, version):
        root = toolchain(version)
        vm = root / (
            "android/API/hermes/libhermes.so"
            if version == 96
            else "android/lib/libhermesvm.so"
        )
        if not vm.is_file():
            self.skipTest(f"locked HBC {version} VM has not been built")
        return vm

    def make_stripped(self, vm, name):
        stripped = self.work / name
        subprocess.run(
            ["llvm-strip", "--strip-all", "-o", stripped, vm], check=True
        )
        return stripped

    def test_legacy_complete_profiles(self):
        expected_arguments = {
            96: {"count_offset": -40, "this_offset": -64},
            97: {"count_offset": -56, "this_offset": -80},
        }
        stable_fields = (
            "hbc_version",
            "ip_register",
            "frame_register",
            "factory_sret",
            "lazy_has_runtime",
            "closure_offset",
            "function_codeblock_offset",
            "module_runtime_offset",
            "pointer_key_offset",
            "factory_instruction",
            "map_instruction",
            "destructor_instruction",
            "lazy_instruction",
            "symbol_handle_instruction",
        )
        for version in (96, 97):
            with self.subTest(version=version):
                vm = self.legacy_vm(version)
                stripped = self.make_stripped(vm, f"legacy{version}.so")
                output = self.work / f"legacy{version}.json"
                result = subprocess.run(
                    [
                        sys.executable,
                        TOOLS / "scan_profile.py",
                        stripped,
                        "--version",
                        str(version),
                        "--emit-profile",
                        output,
                    ],
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(
                    result.returncode, 0, result.stderr + result.stdout
                )
                report = json.loads(result.stdout)
                profile = json.loads(output.read_text())
                self.assertEqual(profile, report["profile"])
                validate_profile(profile)
                expected = json.loads(
                    (ROOT / "profiles" / f"hbc{version}.json").read_text()
                )
                for key in stable_fields:
                    self.assertEqual(profile[key], expected[key], key)
                self.assertIs(profile["factory_sret"], False)
                self.assertIs(profile["lazy_has_runtime"], False)
                self.assertEqual(profile["module_runtime_offset"], 16)
                self.assertEqual(profile["arguments"], expected_arguments[version])
                auto = subprocess.run(
                    [
                        sys.executable,
                        TOOLS / "scan_profile.py",
                        stripped,
                        "--emit-profile",
                        self.work / f"legacy{version}-auto.json",
                    ],
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(auto.returncode, 0, auto.stderr + auto.stdout)
                self.assertEqual(json.loads(auto.stdout)["profile"], profile)

    def test_legacy_mismatch_preserves_outputs(self):
        vm = self.legacy_vm(97)
        stripped = self.make_stripped(vm, "legacy97-baseline.so")
        baseline = scan(stripped, 97, complete=True)["profile"]
        rva = baseline["symbol_handle_rva"]
        with ElfImage(stripped, read_symbols=False) as image:
            offset = next(
                seg["p_offset"] + rva - seg["p_vaddr"]
                for seg in image.elf.iter_segments()
                if seg["p_type"] == "PT_LOAD"
                and seg["p_vaddr"] <= rva < seg["p_vaddr"] + seg["p_filesz"]
            )
        patched = bytearray(stripped.read_bytes())
        patched[offset : offset + 4] = struct.pack(
            "<I", struct.unpack("<I", patched[offset : offset + 4])[0] ^ 1
        )
        mismatch = self.work / "legacy97-mismatch.so"
        mismatch.write_bytes(patched)
        output = self.work / "mismatch.json"
        output.write_text("previous JSON")
        output.with_suffix(".h").write_text("previous header")
        result = subprocess.run(
            [
                sys.executable,
                TOOLS / "scan_profile.py",
                mismatch,
                "--version",
                "97",
                "--emit-profile",
                output,
            ],
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(result.returncode, 0)
        report = json.loads(result.stdout)
        self.assertIn("profile_error", report)
        self.assertNotIn("profile", report)
        self.assertEqual(output.read_text(), "previous JSON")
        self.assertEqual(output.with_suffix(".h").read_text(), "previous header")

    def test_legacy_apk_emits_profile(self):
        for version in (96, 97):
            with self.subTest(version=version):
                vm = self.legacy_vm(version)
                stripped = self.make_stripped(vm, f"legacy-apk{version}.so")
                apk = self.work / f"legacy-apk{version}.apk"
                hbc = ROOT / "tests/fixtures" / f"v{version}.hbc"
                entry = (
                    "lib/arm64-v8a/libhermes.so"
                    if version == 96
                    else "lib/arm64-v8a/libhermesvm.so"
                )
                with ZipFile(apk, "w") as zip_file:
                    zip_file.write(stripped, entry)
                    zip_file.write(hbc, "assets/index.android.bundle")
                before = apk.read_bytes()
                output = self.work / f"legacy-apk{version}.json"
                result = subprocess.run(
                    [
                        sys.executable,
                        TOOLS / "scan_profile.py",
                        apk,
                        "--require-dispatch",
                        "--emit-profile",
                        output,
                    ],
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(
                    result.returncode, 0, result.stderr + result.stdout
                )
                report = json.loads(result.stdout)
                self.assertEqual(report["hbc_version"], version)
                self.assertEqual(
                    json.loads(output.read_text()),
                    scan(stripped, version, complete=True)["profile"],
                )
                self.assertEqual(apk.read_bytes(), before)


if __name__ == "__main__":
    unittest.main()
