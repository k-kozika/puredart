#!/usr/bin/env python3
"""Run the pinned Blutter with the Puredart layout writer in a separate build tree."""

import argparse
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
BLUTTER = ROOT / "dart/third_party/blutter"
PIN = "46c64d36cd9ab493b253e87952d8d56989e6a182"
SOURCE = Path("blutter/src/MetadataWriter.cpp")


def prepare(work):
    marker = work / ".puredart-layout-overlay"
    if work.exists() and (not marker.is_file() or marker.read_text() != PIN):
        raise RuntimeError(f"{work} is not an isolated Puredart Blutter tree")
    if not work.exists():
        work.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=work.parent) as temp:
            with subprocess.Popen(
                ["git", "-C", str(BLUTTER), "archive", PIN], stdout=subprocess.PIPE
            ) as archive:
                with tarfile.open(fileobj=archive.stdout, mode="r|") as files:
                    files.extractall(temp, filter="data")
                if archive.wait() != 0:
                    raise RuntimeError("cannot export pinned Blutter source")
            (Path(temp) / marker.name).write_text(PIN)
            Path(temp).rename(work)

    original = subprocess.check_output(
        ["git", "-C", str(BLUTTER), "show", f"{PIN}:{SOURCE.as_posix()}"], text=True
    )
    anchor = "\nvoid MetadataWriter::Create("
    finish = "    out.close();\n}"
    if original.count(anchor) != 1 or original.count(finish) != 1:
        raise RuntimeError("unexpected pinned MetadataWriter source")
    patched = original.replace(
        anchor, '\n#include "PuredartLayoutWriter.inc"\n' + anchor
    )
    patched = patched.replace(
        finish,
        "    out.close();\n"
        '    write_puredart_layout(app.classes, header_path.parent_path() / "puredart_layout.h", '
        "selected_classes);\n}",
    )
    writer = work / SOURCE
    changed_writer = writer.read_text() != patched
    if changed_writer:
        writer.write_text(patched)
    include = writer.with_name("PuredartLayoutWriter.inc")
    contents = (HERE / "layout_writer.inc").read_bytes()
    changed = not include.exists() or include.read_bytes() != contents
    if changed:
        include.write_bytes(contents)
    return changed or changed_writer


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--metadata-class", action="append", default=[])
    parser.add_argument("--work", type=Path, default=ROOT / "build/blutter-layout")
    args = parser.parse_args()
    work = args.work.resolve()
    changed = prepare(work)
    command = [
        sys.executable,
        work / "blutter.py",
        args.input.resolve(),
        args.output.resolve(),
        "--no-analysis",
    ]
    if changed:
        command.append("--rebuild")
    for selector in args.metadata_class:
        command.extend(("--metadata-class", selector))
    subprocess.run(command, check=True)
    path = args.output / "puredart_layout.h"
    if not path.is_file():
        raise RuntimeError("Blutter did not emit puredart_layout.h")
    print(path.resolve())


if __name__ == "__main__":
    main()
