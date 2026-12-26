"""RuntimeProfile aggregate field order; independent of JSON key ordering."""

import json

PROFILE_FIELDS = (
    "build_id",
    "hbc_version",
    "factory_rva",
    "map_string_rva",
    "destructor_rva",
    "dispatch_table_rva",
    "ret_handler_rva",
    "factory_instruction",
    "map_instruction",
    "destructor_instruction",
    "ip_register",
    "frame_register",
    "factory_sret",
    "lazy_string_rva",
    "symbol_handle_rva",
    "lazy_instruction",
    "symbol_handle_instruction",
    "lazy_has_runtime",
    "closure_offset",
    "function_codeblock_offset",
    "module_runtime_offset",
    "pointer_key_offset",
)


def validate_profile(profile):
    """Check the serialized RuntimeProfile contract before writing any files."""
    if not isinstance(profile, dict):
        raise ValueError("expected a profile object")
    errors = []
    for key in PROFILE_FIELDS:
        if key not in profile:
            errors.append(f"{key}: missing")
            continue
        value = profile[key]
        if key == "build_id":
            if not (
                isinstance(value, str)
                and value
                and len(value) % 2 == 0
                and all(c in "0123456789abcdef" for c in value)
            ):
                errors.append(f"{key}: expected nonempty lowercase hexadecimal bytes")
        elif key in ("factory_sret", "lazy_has_runtime"):
            if type(value) is not bool:
                errors.append(f"{key}: expected boolean")
        elif type(value) is not int:
            errors.append(f"{key}: expected integer")
        elif key == "hbc_version":
            if value not in (96, 97, 98, 99):
                errors.append(f"{key}: unsupported version")
        elif key.endswith("_register"):
            if not 0 <= value <= 30:
                errors.append(f"{key}: invalid general-purpose register")
        elif key == "closure_offset":
            if not -(1 << 31) <= value < (1 << 31):
                errors.append(f"{key}: outside int32 range")
        elif key.endswith("_rva"):
            if not 0 < value < (1 << 64) or value % 4:
                errors.append(f"{key}: expected nonzero aligned ARM64 address")
        elif not 0 <= value < (1 << 32):
            errors.append(f"{key}: outside uint32 range")
        elif key.endswith("_instruction") and not value:
            errors.append(f"{key}: missing instruction")
    if "arguments" in profile:
        layout = profile["arguments"]
        if (
            not isinstance(layout, dict)
            or set(layout) != {"count_offset", "this_offset"}
            or any(type(value) is not int for value in layout.values())
            or not -256 <= layout["this_offset"] < layout["count_offset"] <= -8
            or any(value % 8 for value in layout.values())
        ):
            errors.append(
                "arguments: expected aligned frame offsets for count and this"
            )
    if errors:
        raise ValueError("invalid RuntimeProfile:\n" + "\n".join(errors))


def profile_initializer(profile, separator=", "):
    validate_profile(profile)
    fields = [json.dumps(profile[field]) for field in PROFILE_FIELDS]
    if "arguments" in profile:
        layout = profile["arguments"]
        fields.append(
            "{"
            + separator.join(
                str(layout[key]) for key in ("count_offset", "this_offset")
            )
            + "}"
        )
    return separator.join(fields)


def profile_header(profile, function):
    return (
        '#pragma once\n#include "purehermes/purehermes.h"\n'
        f"inline purehermes::RuntimeProfile {function}() "
        f"{{ return {{{profile_initializer(profile)}}}; }}\n"
    )
