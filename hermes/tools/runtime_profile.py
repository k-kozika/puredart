"""Complete a RuntimeProfile for reviewed ARM64 Hermes code shapes."""

import hashlib
import json
from pathlib import Path
import struct

from profile_fields import validate_profile

COMPLETE_VERSIONS = (98, 99)
FINGERPRINTS = Path(__file__).with_name("runtime_shapes.json")


def signed(value, bits):
    sign = 1 << (bits - 1)
    return (value ^ sign) - sign


def branch_target(pc, word):
    if word & 0x7C000000 == 0x14000000:  # B or BL, without a register operand
        return pc + 4 * signed(word & 0x03FFFFFF, 26)
    return None


def normalized_body(words):
    """Ignore linker address immediates and keep intra-function branch distances."""
    result = []
    previous_page_register = None
    for i, word in enumerate(words):
        next_page_register = None
        target = branch_target(4 * i, word)
        opcode = word & 0x9F000000
        if target is not None and not 0 <= target < 4 * len(words):
            word &= 0xFC000000
        elif opcode in (0x10000000, 0x90000000):  # ADR, ADRP
            if opcode == 0x90000000:
                next_page_register = word & 31
            word &= 0x9F00001F
        elif (
            previous_page_register is not None
            and (word >> 5) & 31 == previous_page_register
            and word & 0xFFC00000 in (0x91000000, 0xF9400000)
        ):
            # ADD or LDR using the address page from the previous instruction.
            word &= 0xFFC003FF
        previous_page_register = next_page_register
        result.append(word)
    return struct.pack(f"<{len(result)}I", *result)


def fingerprint(words):
    return hashlib.sha256(normalized_body(words)).hexdigest()


def locate(code, record):
    prefix = tuple(int(word, 16) for word in record["prefix"])
    count = record["words"]
    matches = []
    for base, words in code:
        for i, word in enumerate(words):
            if word != prefix[0] or words[i : i + len(prefix)] != prefix:
                continue
            body = words[i : i + count]
            if len(body) == count and fingerprint(body) == record["sha256"]:
                matches.append((base + 4 * i, body))
    return matches


def layout_from_handlers(read, relative, pin, table, ret, loads):
    # The matched build uses the same IP and frame registers at Call and Ret.
    if loads["operand_load_rva"] != ret:
        raise ValueError("Ret IP is not verified at handler entry")
    ip = loads["ip_register_at_load"]
    frame = loads["frame_register_at_load"]
    env = relative.get(table + 8 * pin["parent_environment_opcode"])
    call = relative.get(table + 8 * pin["call_opcode"])
    if env is None or call is None:
        raise ValueError("missing GetParentEnvironment or Call relocation")
    env_words = read(env, 3)
    if (
        len(env_words) != 3
        or env_words[0] & 0xFFE00FFF != (0xF8400008 | (frame << 5))
        or env_words[1:] != (0x9240BD08, 0xB9401509)
    ):
        raise ValueError("callee load in GetParentEnvironment is unsupported")
    closure = signed((env_words[0] >> 12) & 0x1FF, 9)
    if not -256 <= closure <= -8 or closure % 8:
        raise ValueError("invalid frame-relative callee slot")

    body = read(call, 25)
    if len(body) != 25:
        raise ValueError("Call handler is truncated")
    frame_top = body[5] & 31
    if (
        body[:3] != (0x39400F29, 0xAA1903E8, 0x91001339)
        or (ip, frame) != (25, 28)
        or frame_top == 31
        or body[5] & 0xFFC003E0 != 0xF9400260
        or body[6] != 0xD100238B  # Saved frame base is frameRegs minus one word.
        or body[8] != 0xF86A7B8A  # Load the callee from the caller's frame.
        or body[12] != (0xF800000A | (frame_top << 5) | (((closure + 8) & 0x1FF) << 12))
        or body[14:17] != (0x39400909, 0xF8697B89, 0xEB0A013F)
        or body[17] & 0xFF00001F != 0x54000003  # Reject non-object tag.
        or body[18:22] != (0x9240BD29, 0xB940012A, 0x53197D4A, 0x7100955F)
        or body[22] & 0xFF00001F != 0x54000001  # Reject non-JSFunction kind.
        or body[23] & 0xFFC003FF != 0xF9400139  # LDR CodeBlock directly from closure.
        or body[24] != 0xF9400B29  # Read the bytecode pointer from that CodeBlock.
    ):
        raise ValueError("callee store or direct CodeBlock load in Call is unsupported")
    codeblock = 8 * ((body[23] >> 10) & 0xFFF)
    if not 0 < codeblock < 256:
        raise ValueError("invalid CodeBlock member offset")
    return (
        closure,
        codeblock,
        {
            "callee_load_rva": env,
            "callee_store_rva": call + 4 * 12,
            "codeblock_load_rva": call + 4 * 23,
        },
    )


def argument_offsets(read, relative, pin, table):
    address = relative.get(table + 8 * pin["load_param_opcode"])
    if address is None:
        raise ValueError("missing LoadParam relocation")
    words = read(address, 10)
    if (
        len(words) != 10
        or words[0] != 0x39400B28
        or words[1] & 0xFFE00FFF != 0xB8400389  # LDUR Wcount from frame
        or words[2:8]
        != (0x6B08013F, 0x54000143, 0x52800029, 0xCB080128, 0x39400729, 0x8B080F88)
        or words[8] & 0xFFE00FFF != 0xF8400108  # LDUR value from indexed frame
        or words[9] != 0xF8297B88
    ):
        raise ValueError("unsupported LoadParam argument sequence")
    count = signed((words[1] >> 12) & 0x1FF, 9)
    # LoadParam computes frame + 8 * (1 - parameter), then adds the
    # immediate below. Parameter 0 is this and parameter 1 is argument 0.
    this = 8 + signed((words[8] >> 12) & 0x1FF, 9)
    return {"count_offset": count, "this_offset": this}, address


def resolve_functions(signatures, code, read):
    locations = {}
    for name in ("factory", "map_string", "destructor"):
        matches = locate(code, signatures[name])
        if len(matches) != 1:
            raise ValueError(f"{name} has {len(matches)} matches")
        locations[name] = matches[0]

    # Some char16_t specializations have identical normalized code. Resolve
    # the char specializations through the actual ASCII branch and calls.
    for entry, index, name in (
        ("map_string", 21, "map_ascii"),
        ("map_ascii", 18, "symbol_handle"),
        ("map_ascii", 31, "lazy_string"),
    ):
        base, body = locations[entry]
        target = branch_target(base + 4 * index, body[index])
        if target is None:
            raise ValueError(f"missing branch from {entry} to {name}")
        shape = signatures[name]
        data = read(target, shape["words"])
        if len(data) != shape["words"] or fingerprint(data) != shape["sha256"]:
            raise ValueError(f"{entry} branch to {name} has an unsupported target")
        locations[name] = (target, data)
    return locations


def resolve_profile(report, code, relative, pin):
    version = report["hbc_version"]
    if version not in COMPLETE_VERSIONS or report["status"] != "candidate":
        raise ValueError(
            "complete profiles require a supported HBC 98/99 interpreter candidate"
        )
    [candidate] = report["candidates"]
    [loads] = candidate["ret_load_candidates"]
    table, ret = candidate["dispatch_table_rva"], candidate["ret_handler_rva"]

    def read(address, count):
        if address % 4 == 0:
            for base, words in code:
                first = (address - base) // 4
                if 0 <= first and first + count <= len(words):
                    return words[first : first + count]
        return ()

    closure, codeblock, evidence = layout_from_handlers(
        read, relative, pin, table, ret, loads
    )
    shapes = json.loads(FINGERPRINTS.read_text())
    shapes_matched = []
    rejected = []
    for shape in shapes:
        try:
            found = resolve_functions(shape["functions"], code, read)
        except ValueError as error:
            rejected.append(f"{shape['name']}: {error}")
        else:
            shapes_matched.append((shape["name"], found))
    if len(shapes_matched) != 1:
        detail = "; ".join(rejected) if rejected else "ambiguous shape"
        raise ValueError("could not resolve one complete function shape: " + detail)

    name, locations = shapes_matched[0]
    ascii = locations["map_ascii"][0]
    if len({address for address, _ in locations.values()}) != len(locations):
        raise ValueError("duplicate function entry")

    _, factory = locations["factory"]
    if 0xAA0803F3 not in factory or 0xF900027B not in factory:
        raise ValueError("factory indirect result register is unsupported")
    # The checked ASCII helper passes Runtime in x1, bytes in x2/x3 and hash
    # in w4 to both string functions. The Call path loads CodeBlock directly.
    profile = {
        "build_id": report["build_id"],
        "hbc_version": version,
        "dispatch_table_rva": table,
        "ret_handler_rva": ret,
        "ip_register": loads["ip_register_at_load"],
        "frame_register": loads["frame_register_at_load"],
        "factory_sret": True,
        "lazy_has_runtime": True,
        "closure_offset": closure,
        "function_codeblock_offset": codeblock,
        "module_runtime_offset": 0,
        "pointer_key_offset": 0,
    }
    for field, instruction in [
        ("factory", "factory"),
        ("map_string", "map"),
        ("destructor", "destructor"),
        ("lazy_string", "lazy"),
        ("symbol_handle", "symbol_handle"),
    ]:
        address, body = locations[field]
        profile[field + "_rva"] = address
        profile[instruction + "_instruction"] = body[0]
    try:
        profile["arguments"], evidence["load_param_rva"] = argument_offsets(
            read, relative, pin, table
        )
    except ValueError as error:
        evidence["arguments_unverified"] = str(error)
    validate_profile(profile)
    evidence.update(
        shape=name,
        factory_sret_rva=profile["factory_rva"] + 4 * factory.index(0xAA0803F3),
        ascii_mapping_rva=ascii,
        symbol_handle_call_rva=ascii + 4 * 18,
        lazy_string_call_rva=ascii + 4 * 31,
    )
    return profile, evidence
