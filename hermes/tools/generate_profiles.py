#!/usr/bin/env python3
"""Embed reviewed RuntimeProfile JSON without runtime JSON dependencies."""

import argparse
import json
import pathlib

from profile_fields import PROFILE_FIELDS, validate_profile


def unique_fields(pairs):
    fields = {}
    for key, value in pairs:
        if key in fields:
            raise ValueError(f"duplicate field {key}")
        fields[key] = value
    return fields


def generate(directory, output):
    seen = {}
    lines = [
        "// Generated from profiles/*.json. Select exact build IDs only.",
        "static std::vector<RuntimeProfile> builtin_profiles() { return {",
    ]
    for path in sorted(directory.glob("*.json")):
        try:
            profile = json.loads(path.read_text(), object_pairs_hook=unique_fields)
            validate_profile(profile)
        except ValueError as error:
            raise ValueError(f"{path}: {error}") from error
        build_id = profile["build_id"]
        if build_id in seen:
            raise ValueError(f"{path}: duplicate build_id {build_id} in {seen[build_id]}")
        seen[build_id] = path
        lines.append(
            "{"
            + ",".join(
                json.dumps(value) if isinstance(value, (str, bool)) else str(value)
                for value in (profile[key] for key in PROFILE_FIELDS)
            )
            + "},"
        )
    lines.append("}; }")
    output.write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("directory", type=pathlib.Path)
    p.add_argument("output", type=pathlib.Path)
    a = p.parse_args()
    generate(a.directory, a.output)
