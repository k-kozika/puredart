#!/usr/bin/env python3
"""Integration check for puredart_layout.h emitted by the pinned Blutter.

uv run --locked --group blutter python dart/tests/check_layout_export.py \
    --apk app-release.apk --metadata-class _MyHomePageState
"""

import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
REPO = ROOT.parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--apk", type=Path, required=True)
    parser.add_argument("--work", type=Path, default=REPO / "build/blutter-layout")
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--metadata-class", action="append", default=[])
    args = parser.parse_args()

    selectors = args.metadata_class or ["_MyHomePageState"]
    with tempfile.TemporaryDirectory(prefix="puredart-layout-export-") as directory:
        output = Path(directory)
        command = [
            sys.executable,
            str(ROOT / "tools/blutter/export_layout.py"),
            str(args.apk.resolve()),
            str(output),
            "--work",
            str(args.work.resolve()),
        ]
        for selector in selectors:
            command += ["--metadata-class", selector]
        subprocess.run(command, check=True)

        consumer = ROOT / "tests/fixtures/layout_consumer.cpp"
        executable = output / "layout_consumer"
        subprocess.run(
            [
                args.cxx,
                "-std=c++17",
                "-I",
                str(ROOT / "include"),
                "-I",
                str(ROOT / "third_party/blutter/blutter/src"),
                "-I",
                str(output),
                str(consumer),
                str(ROOT / "src/collections.cpp"),
                str(ROOT / "src/fields.cpp"),
                str(ROOT / "src/meta.cpp"),
                str(ROOT / "src/vm.cpp"),
                str(output / "blutter_meta.cpp"),
                "-o",
                str(executable),
            ],
            check=True,
        )
        subprocess.run([str(executable)], check=True)
    print("layout export integration checks passed")


if __name__ == "__main__":
    main()
