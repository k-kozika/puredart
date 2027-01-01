"""Complete a RuntimeProfile for reviewed ARM64 Hermes code shapes."""

import hashlib
import json
from pathlib import Path
import struct

from profile_fields import validate_profile

COMPLETE_VERSIONS = (96, 97, 98, 99)
LEGACY_VERSIONS = (96, 97)
FINGERPRINTS = Path(__file__).with_name("runtime_shapes.json")


def signed(value, bits):
    sign = 1 << (bits - 1)
    return (value ^ sign) - sign


def branch_target(pc, word):
    if word & 0x7C000000 == 0x14000000:  # B or BL, without a register operand
        return pc + 4 * signed(word & 0x03FFFFFF, 26)
    return None


def is_b(word):
    return word & 0xFC000000 == 0x14000000


def is_bl(word):
    return word & 0xFC000000 == 0x94000000


def tbz_target(pc, word):
    if word & 0x7E000000 != 0x36000000:
        return None
    return pc + 4 * signed((word >> 5) & 0x3FFF, 14)


def ldr_offset(word):
    """Decode LDR Wt/Xt, [Xn, #imm] with a scaled unsigned offset."""
    if word & 0xFFC00000 == 0xF9400000:
        size = 8
    elif word & 0xFFC00000 == 0xB9400000:
        size = 4
    else:
        return None
    return (
        size,
        word & 31,
        (word >> 5) & 31,
        ((word >> 10) & 0xFFF) * size,
    )


def ldur_offset(word):
    """Decode LDUR Wt/Xt, [Xn, #imm9] with a signed unscaled offset."""
    if word & 0xFFE00C00 == 0xF8400000:
        size = 8
    elif word & 0xFFE00C00 == 0xB8400000:
        size = 4
    else:
        return None
    return (
        size,
        word & 31,
        (word >> 5) & 31,
        signed((word >> 12) & 0x1FF, 9),
    )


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


def layout_from_legacy_handlers(
    read, relative, pin, table, ret, loads, destructor
):
    if loads["operand_load_rva"] != ret:
        raise ValueError("Ret IP is not verified at handler entry")
    ip = loads["ip_register_at_load"]
    frame = loads["frame_register_at_load"]
    env_opcode = pin["parent_environment_opcode"]
    if env_opcode is None:
        env_opcode = pin["get_environment_opcode"]
    env = relative.get(table + 8 * env_opcode)
    call = relative.get(table + 8 * pin["call_opcode"])
    if env is None or call is None:
        raise ValueError("missing environment or Call relocation")
    env_words = read(env, 4)
    if (
        len(env_words) != 4
        or env_words[0] & 0xFFE00FFF != (0xF8400008 | (frame << 5))
        or not (
            env_words[1:3] == (0x9240BD08, 0xB9401509)
            or (
                env_words[1] == (0x39400809 | (ip << 5))
                and env_words[2:4] == (0x9240BD08, 0xF9401508)
            )
        )
    ):
        raise ValueError("callee load in environment handler is unsupported")
    closure = signed((env_words[0] >> 12) & 0x1FF, 9)
    if not -256 <= closure <= -8 or closure % 8:
        raise ValueError("invalid frame-relative callee slot")

    body = read(call, 128)
    if (
        len(body) != 128
        or body[0] != (0x39400C08 | (ip << 5))
        or body[3] & 0xFFFFFFE0 != (0x91001000 | (ip << 5))
        or body[3] & 31 == 31
    ):
        raise ValueError("Call handler entry is unsupported")
    candidates = []
    for i in range(len(body) - 1):
        first = ldr_offset(body[i])
        second = ldr_offset(body[i + 1])
        if (
            not first
            or first[0] != 8
            or first[1] != first[2]
            or not second
            or second[0] != 8
            or second[2] == first[1]
        ):
            continue
        code_register = first[1]
        key_register = second[1]
        for j in range(i + 2, min(i + 9, len(body) - 1)):
            eor = body[j]
            if eor & 0xFFE0FC00 != 0xCA000000:
                continue
            rm, rn, rd = (eor >> 16) & 31, (eor >> 5) & 31, eor & 31
            if {rm, rn} != {code_register, key_register}:
                continue
            after = ldr_offset(body[j + 1])
            if not after or after[0] != 8 or after[2] != rd:
                continue
            candidates.append((i, j, first[3], second[3]))
    if len(candidates) != 1:
        raise ValueError("Call handler CodeBlock decryption path is unsupported")
    code_index, eor_index, codeblock, pointer_key = candidates[0]
    if not 0 < codeblock < 256 or codeblock % 8:
        raise ValueError("invalid CodeBlock member offset")
    if not 0 < pointer_key < (1 << 24) or pointer_key % 8:
        raise ValueError("invalid pointer encryption key offset")

    module_register = None
    for word in destructor[1]:
        if (
            word & 0xFFE0FFE0 == 0xAA0003E0
            and (word >> 16) & 31 == 0
        ):
            module_register = word & 31
            break
    if module_register is None:
        raise ValueError("destructor module register is unsupported")
    module_loads = {}
    for i, word in enumerate(destructor[1]):
        load = ldr_offset(word)
        if load and load[0] == 8 and load[2] == module_register:
            module_loads.setdefault(load[3], []).append((i, load[1]))
    repeated = {
        offset: loads
        for offset, loads in module_loads.items()
        if offset > 0 and offset % 8 == 0 and len(loads) >= 2
    }
    if len(repeated) != 1:
        raise ValueError("RuntimeModule runtime_ offset is unsupported")
    module_runtime, runtime_loads = next(iter(repeated.items()))
    first_index, runtime_register = runtime_loads[0]
    if not any(
        (load := ldr_offset(word))
        and load[0] == 8
        and load[2] == runtime_register
        for word in destructor[1][first_index + 1 : first_index + 4]
    ):
        raise ValueError("RuntimeModule runtime_ load is unsupported")

    return (
        closure,
        codeblock,
        module_runtime,
        pointer_key,
        {
            "callee_load_rva": env,
            "call_handler_rva": call,
            "codeblock_load_rva": call + 4 * code_index,
            "pointer_key_load_rva": call + 4 * (code_index + 1),
            "codeblock_decrypt_rva": call + 4 * eor_index,
            "module_runtime_load_rva": destructor[0] + 4 * first_index,
        },
    )


def argument_offsets(read, relative, pin, table, ip, frame):
    address = relative.get(table + 8 * pin["load_param_opcode"])
    if address is None:
        raise ValueError("missing LoadParam relocation")
    words = read(address, 16)
    if len(words) < 10:
        raise ValueError("truncated LoadParam argument sequence")
    count_load = ldur_offset(words[1])
    if (
        words[0] != (0x39400808 | (ip << 5))
        or not count_load
        or count_load[:3] != (4, 9, frame)
        or words[2] != 0x6B08013F
        or words[3] & 0xFF00001F != 0x54000003
    ):
        raise ValueError("unsupported LoadParam argument sequence")
    tail = []
    for i, word in enumerate(words[4:], 4):
        if word & 0x7FE0FFE0 == 0x2A0003E0 and (word & 31) not in (ip, frame, 8, 9):
            continue
        tail.append(word)
        if len(tail) == 6:
            break
    this_load = ldur_offset(tail[4]) if len(tail) == 6 else None
    branch_target_index = 3 + signed((words[3] >> 5) & 0x7FFFF, 19)
    if (
        not this_load or this_load[:3] != (8, 8, 8)
        or tail[:4] != [0x52800029, 0xCB080128, 0x39400409 | (ip << 5),
                        0x8B080C08 | (frame << 5)]
        or tail[5] != (0xF8297808 | (frame << 5))
        or branch_target_index <= i
    ):
        raise ValueError("unsupported LoadParam result store")
    count = count_load[3]
    # LoadParam computes frame + 8 * (1 - parameter), then adds the
    # immediate below. Parameter 0 is this and parameter 1 is argument 0.
    this = 8 + this_load[3]
    return {"count_offset": count, "this_offset": this}, address


def dispatch_layout(read, relative, pin, candidate, profile):
    table = profile["dispatch_table_rva"]
    ip, frame = profile["ip_register"], profile["frame_register"]
    refs = candidate["dispatch_references"]
    if not refs or any(read(ref["branch_rva"], 1) != (0xD61F0100,) for ref in refs):
        raise ValueError("table dispatch does not verify x8 as the branch register")
    if 8 in (ip, frame):
        raise ValueError("table dispatch scratch overlaps the IP or frame")
    if "arguments" not in profile:
        raise ValueError("missing verified argument layout")

    target = relative.get(table + 8 * pin["get_new_target_opcode"])
    body = read(target, 12) if target is not None else ()
    if not body or body[0] & 0xFFFFFFE0 != (0x39400400 | (ip << 5)):
        raise ValueError("GetNewTarget does not load its destination from the verified IP")
    index = body[0] & 31
    expected_offset = profile["arguments"]["count_offset"] - 8
    target_loads = []
    for i, word in enumerate(body[1:5], 1):
        load = ldur_offset(word)
        if not load or load[0] != 8 or load[2:] != (frame, expected_offset):
            continue
        register = load[1]
        store = 0xF8207800 | (index << 16) | (frame << 5) | register
        for j in range(i + 1, min(8, len(body))):
            if body[j] != store:
                continue
            protected = (ip, frame, index, register)
            between = body[1:i] + body[i + 1:j]
            if all(
                word == 0xD503201F or (
                    word & 0x7FE0FFE0 == 0x2A0003E0 and (word & 31) not in protected
                )
                for word in between
            ):
                target_loads.append(i)
    if len(target_loads) != 1 or expected_offset != profile["closure_offset"] + 8:
        raise ValueError("GetNewTarget does not verify the constructor slot")

    ret = profile["ret_handler_rva"]
    body = read(ret, 20)
    restored = []
    for i, word in enumerate(body[:8]):
        adjustment = (word >> 10) & 0xFFF
        if word & 0xFFC003E0 != (0xD1000000 | (frame << 5)) or adjustment not in (8, 16):
            continue  # SUB Xt, Xframe, #n obtains the previous frame base.
        base = word & 31
        for j in range(i + 1, min(i + 8, len(body) - 2)):
            store = body[j]
            if store & 0xFFC0001F != (0xF9000000 | base):
                continue
            runtime = (store >> 5) & 31
            previous = ldur_offset(body[j + 1])
            if not previous or previous[0] != 8 or previous[2:] != (frame, -adjustment - 8):
                continue
            # Adjacent runtime fields store the stack pointer and previous frame.
            if body[j + 2] != (((store + (3 << 10)) & ~31) | previous[1]):
                continue
            # Some releases use a temporary copy of the live Runtime register.
            for prior in reversed(body[:j]):
                if prior & 0xFFE0FFFF == (0xAA0003E0 | runtime):
                    runtime = (prior >> 16) & 31
                    break
            if 19 <= runtime <= 28 and runtime not in (ip, frame):
                restored.append((runtime, ret + 4 * j))
    if len(restored) != 1:
        raise ValueError("Ret does not uniquely verify the Runtime register")
    runtime, restore_site = restored[0]

    count = pin["opcode_count"]
    checksum = 14695981039346656037
    for opcode in range(count):
        handler = relative.get(table + 8 * opcode)
        word = read(handler, 1) if handler is not None else ()
        if not word:
            raise ValueError("dispatch handler is missing executable bytes")
        for value in (handler, word[0]):
            checksum = ((checksum ^ value) * 1099511628211) & ((1 << 64) - 1)
    return (
        {"opcode_count": count, "runtime_register": runtime,
         "new_target_offset": expected_offset, "fingerprint": checksum},
        {"new_target_load_rva": target + 4 * target_loads[0],
         "runtime_restore_rva": restore_site},
    )


def resolve_functions(signatures, code, read, *, legacy):
    if legacy:
        if "map_ascii" in signatures:
            raise ValueError("uses a modern mapping shape for a legacy VM")
    else:
        if "map_ascii" not in signatures:
            raise ValueError("uses a legacy mapping shape for a modern VM")
    locations = {}
    for name in ("factory", "map_string", "destructor"):
        matches = locate(code, signatures[name])
        if len(matches) != 1:
            raise ValueError(f"{name} has {len(matches)} matches")
        locations[name] = matches[0]

    if not legacy:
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

    # HBC 96/97 inlines the string mapping and has separate char/char16_t paths.
    map_base, map_body = locations["map_string"]
    if tbz_target(map_base + 4 * 27, map_body[27]) != map_base + 4 * 69:
        raise ValueError("ASCII branch in map_string is unsupported")

    def call_at(index, name):
        word = map_body[index]
        target = branch_target(map_base + 4 * index, word)
        if not is_bl(word) or target is None:
            raise ValueError(f"missing {name} call in map_string")
        return target

    handle = call_at(33, "symbol_handle")
    shape = signatures["symbol_handle"]
    data = read(handle, shape["words"])
    if len(data) != shape["words"] or fingerprint(data) != shape["sha256"]:
        raise ValueError("map_string call to symbol_handle has an unsupported target")
    locations["symbol_handle"] = (handle, data)

    wrapper = call_at(74, "lazy_string")
    wrapper_words = read(wrapper, 1)
    if len(wrapper_words) != 1 or not is_b(wrapper_words[0]):
        raise ValueError("map_string lazy_string wrapper is unsupported")
    lazy = branch_target(wrapper, wrapper_words[0])
    shape = signatures["lazy_string"]
    data = read(lazy, shape["words"]) if lazy is not None else ()
    if len(data) != shape["words"] or fingerprint(data) != shape["sha256"]:
        raise ValueError("map_string call to lazy_string has an unsupported target")
    locations["lazy_string"] = (lazy, data)

    utf16_handle = call_at(63, "UTF-16 symbol_handle")
    utf16_lazy = call_at(81, "UTF-16 lazy_string")
    fatal = call_at(68, "fatal")
    end = map_base + 4 * len(map_body)
    for name, target in (
        ("UTF-16 symbol_handle", utf16_handle),
        ("UTF-16 lazy_string", utf16_lazy),
        ("fatal", fatal),
    ):
        if map_base <= target < end:
            raise ValueError(f"{name} call in map_string is unsupported")
    if utf16_handle == handle or utf16_lazy == wrapper:
        raise ValueError("map_string ASCII and UTF-16 paths are not distinct")
    return locations


def binding_only_profile(read, relative, pin, candidate, report, code, shapes):
    matches = []
    for shape in shapes:
        if shape.get("binding_only") != report["hbc_version"]:
            continue
        factory = locate(code, shape["functions"]["factory"])
        destructor = locate(code, shape["functions"]["destructor"])
        if len(factory) == len(destructor) == 1:
            matches.append((shape["name"], factory[0], destructor[0]))
    if len(matches) != 1:
        raise ValueError("could not resolve a unique binding-only shape")
    name, (factory, factory_body), (destructor, body) = matches[0]
    # These three loads in the reviewed destructor first load Runtime from
    # RuntimeModule and use it as the receiver of Runtime::unregisterModule.
    module_load = ldr_offset(body[13])
    if (
        body[6] != 0xAA0003F3
        or not module_load or module_load[:3] != (8, 8, 19)
        or body[19] != body[13]
        or body[25] != (body[13] & ~31)
        or not is_bl(body[27])
    ):
        raise ValueError("binding-only destructor does not verify its Runtime member")
    ip = candidate["ret_load_candidates"][0]["ip_register_at_load"]
    frame = candidate["ret_load_candidates"][0]["frame_register_at_load"]
    ret = candidate["ret_handler_rva"]
    if candidate["ret_load_candidates"][0]["operand_load_rva"] != ret:
        raise ValueError("Ret IP is not verified at handler entry")
    table = candidate["dispatch_table_rva"]
    arguments, load_site = argument_offsets(read, relative, pin, table, ip, frame)
    profile = {
        "build_id": report["build_id"],
        "hbc_version": report["hbc_version"],
        "factory_rva": factory,
        "factory_instruction": factory_body[0],
        "destructor_rva": destructor,
        "destructor_instruction": body[0],
        "dispatch_table_rva": table,
        "ret_handler_rva": ret,
        "ip_register": ip,
        "frame_register": frame,
        "factory_sret": False,
        "map_string_rva": 0,
        "map_instruction": 0,
        "lazy_string_rva": 0,
        "lazy_instruction": 0,
        "symbol_handle_rva": 0,
        "symbol_handle_instruction": 0,
        "lazy_has_runtime": False,
        "closure_offset": arguments["count_offset"] - 16,
        "function_codeblock_offset": 0,
        "module_runtime_offset": module_load[3],
        "pointer_key_offset": 0,
        "arguments": arguments,
    }
    profile["dispatch"], dispatch_evidence = dispatch_layout(read, relative, pin, candidate, profile)
    validate_profile(profile)
    return profile, {"shape": name, "load_param_rva": load_site,
                     "module_runtime_load_rva": destructor + 4 * 13,
                     "dispatch_layout": dispatch_evidence}


def resolve_profile(report, code, relative, pin):
    version = report["hbc_version"]
    if version not in COMPLETE_VERSIONS or report["status"] != "candidate":
        raise ValueError(
            "complete profiles require a supported HBC 96/97/98/99 interpreter candidate"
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

    shapes = json.loads(FINGERPRINTS.read_text())
    shapes_matched = []
    rejected = []
    legacy = version in LEGACY_VERSIONS
    for shape in shapes:
        if "binding_only" in shape:
            continue
        try:
            found = resolve_functions(shape["functions"], code, read, legacy=legacy)
        except ValueError as error:
            rejected.append(f"{shape['name']}: {error}")
        else:
            shapes_matched.append((shape["name"], found))
    if len(shapes_matched) != 1:
        if not shapes_matched and any(
            shape.get("binding_only") == version for shape in shapes
        ):
            try:
                return binding_only_profile(read, relative, pin, candidate, report, code, shapes)
            except ValueError as error:
                rejected.append(str(error))
        detail = "; ".join(rejected) if rejected else "ambiguous shape"
        raise ValueError("could not resolve one complete function shape: " + detail)

    name, locations = shapes_matched[0]
    if len({address for address, _ in locations.values()}) != len(locations):
        raise ValueError("duplicate function entry")
    if legacy:
        closure, codeblock, module_runtime, pointer_key, evidence = (
            layout_from_legacy_handlers(
                read, relative, pin, table, ret, loads, locations["destructor"]
            )
        )
    else:
        closure, codeblock, evidence = layout_from_handlers(
            read, relative, pin, table, ret, loads
        )
        module_runtime = pointer_key = 0

    _, factory = locations["factory"]
    if legacy:
        if 0xAA0803F3 in factory or 0xF900027B in factory:
            raise ValueError("legacy factory has unexpected sret lowering")
    elif 0xAA0803F3 not in factory or 0xF900027B not in factory:
        raise ValueError("factory indirect result register is unsupported")
    # The checked ASCII helpers pass Runtime (or no Runtime for the legacy
    # shape), the bytes and the hash in the same registers on both paths.
    profile = {
        "build_id": report["build_id"],
        "hbc_version": version,
        "dispatch_table_rva": table,
        "ret_handler_rva": ret,
        "ip_register": loads["ip_register_at_load"],
        "frame_register": loads["frame_register_at_load"],
        "factory_sret": not legacy,
        "lazy_has_runtime": not legacy,
        "closure_offset": closure,
        "function_codeblock_offset": codeblock,
        "module_runtime_offset": module_runtime,
        "pointer_key_offset": pointer_key,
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
            read,
            relative,
            pin,
            table,
            loads["ip_register_at_load"],
            loads["frame_register_at_load"],
        )
    except ValueError as error:
        evidence["arguments_unverified"] = str(error)
    try:
        profile["dispatch"], evidence["dispatch_layout"] = dispatch_layout(
            read, relative, pin, candidate, profile
        )
    except ValueError as error:
        evidence["dispatch_unverified"] = str(error)
    validate_profile(profile)
    if legacy:
        map_base, map_body = locations["map_string"]
        wrapper = branch_target(map_base + 4 * 74, map_body[74])
        evidence.update(
            shape=name,
            ascii_branch_rva=map_base + 4 * 27,
            symbol_handle_call_rva=map_base + 4 * 33,
            lazy_string_call_rva=map_base + 4 * 74,
            lazy_wrapper_rva=wrapper,
        )
    else:
        ascii = locations["map_ascii"][0]
        evidence.update(
            shape=name,
            factory_sret_rva=profile["factory_rva"] + 4 * factory.index(0xAA0803F3),
            ascii_mapping_rva=ascii,
            symbol_handle_call_rva=ascii + 4 * 18,
            lazy_string_call_rva=ascii + 4 * 31,
        )
    return profile, evidence
