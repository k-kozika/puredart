"""Stage the checked interpreter adapter for a supported pinned Hermes source."""

import pathlib
import shutil

HERMES = pathlib.Path(__file__).resolve().parents[1]
SUPPORTED_VERSIONS = (96, 97, 98, 99)

INCLUDE_SITE = (
    '#include "Interpreter-internal.h"\n',
    '#include "Interpreter-internal.h"\n'
    '#include "PureHermesAdapter/InterpreterHooks.inc"\n',
)

RET_VALUE = (
    "        if (::purehermes::InterpreterAccess::active()) {\n"
    "          CAPTURE_IP_ASSIGN(auto hooked, ::purehermes::InterpreterAccess::after(\n"
    "              runtime, curCodeBlock, FRAME, O1REG(Ret)));\n"
    "          if (hooked == ExecutionStatus::EXCEPTION) goto exception;\n"
    "          res = *hooked;\n"
    "        } else {\n"
    "          res = O1REG(Ret);\n"
    "        }\n"
)

RET_EXIT = (
    "        PROFILER_EXIT_FUNCTION(curCodeBlock);\n"
    "\n#ifdef HERMES_MEMORY_INSTRUMENTATION\n"
    "        runtime.popCallStack();\n"
    "#endif\n"
)

RET_SITE = (
    RET_EXIT + "\n        // Store the return value.\n        res = O1REG(Ret);\n"
)

MODERN_SITES = (
    (
        "    // Allocate the registers for the new frame. As with ProhibitInvoke,",
        "    // A skipped call leaves the caller's frame installed.\n"
        "    if (auto skipped = ::purehermes::InterpreterAccess::before(\n"
        "            runtime, curCodeBlock, newFrame)) {\n"
        "#ifdef HERMES_MEMORY_INSTRUMENTATION\n"
        "      runtime.popCallStack();\n"
        "#endif\n"
        "      return *skipped;\n"
        "    }\n\n"
        "    // Allocate the registers for the new frame. As with ProhibitInvoke,",
    ),
    (
        "        // Allocate the registers for the new frame.\n",
        "        // Write the skipped result in the caller and resume at its next opcode.\n"
        "        if (auto skipped = ::purehermes::InterpreterAccess::before(\n"
        "                runtime, calleeBlock, newFrame)) {\n"
        "#ifdef HERMES_MEMORY_INSTRUMENTATION\n"
        "          runtime.popCallStack();\n"
        "#endif\n"
        "          O1REG(Call) = *skipped;\n"
        "          ip = nextIP;\n"
        "          DISPATCH;\n"
        "        }\n\n"
        "        // Allocate the registers for the new frame.\n",
    ),
    (RET_SITE, RET_VALUE + "\n" + RET_EXIT),
)

LEGACY_ENTRY = (
    "      goto handleExceptionInParent;\n"
    "    }\n"
    "  } else {\n"
    "    // Point frameRegs to the first register in the frame.\n"
)

LEGACY_SITES = (
    (
        LEGACY_ENTRY,
        "      goto handleExceptionInParent;\n"
        "    }\n"
        "    // Native entry and interpreted calls both install their frame here.\n"
        "    if (auto skipped = ::purehermes::InterpreterAccess::before(\n"
        "            runtime, curCodeBlock, newFrame)) {\n"
        "      res = *skipped;\n"
        "      goto pureHermesReturnToCaller;\n"
        "    }\n"
        "  } else {\n"
        "    // Point frameRegs to the first register in the frame.\n",
    ),
    (RET_SITE, RET_VALUE + "\n      pureHermesReturnToCaller:\n" + RET_EXIT),
)


def stage(source: pathlib.Path, target: pathlib.Path, version: int) -> pathlib.Path:
    version_header = source / "include/hermes/BCGen/HBC/BytecodeVersion.h"
    if (
        version not in SUPPORTED_VERSIONS
        or f"BYTECODE_VERSION = {version};" not in version_header.read_text()
    ):
        raise ValueError(
            f"Unsupported or mismatched interpreter adapter version: {version}"
        )
    interpreter = pathlib.Path("lib/VM/Interpreter.cpp")
    content = (source / interpreter).read_text()
    sites = MODERN_SITES if version >= 98 else LEGACY_SITES
    for anchor, replacement in (INCLUDE_SITE, *sites):
        if content.count(anchor) != 1:
            raise ValueError(
                f"Expected one interpreter adapter site for {anchor.strip()}"
            )
        content = content.replace(anchor, replacement)

    if (
        source.resolve() == target.resolve()
        or source.resolve() in target.resolve().parents
    ):
        raise ValueError("Stage into a separate directory outside the pinned source")
    if not target.exists():
        shutil.copytree(source, target)
    adapter = target / interpreter.parent / "PureHermesAdapter"
    adapter.mkdir(exist_ok=True)
    hooks = (HERMES / "adapter/InterpreterHooks.inc").read_text()
    staged_hooks = adapter / "InterpreterHooks.inc"
    hooks = f"#define PUREHERMES_ADAPTER_HBC_VERSION {version}\n" + hooks
    if not staged_hooks.exists() or staged_hooks.read_text() != hooks:
        staged_hooks.write_text(hooks)
    shutil.copytree(
        HERMES / "include/purehermes", target / "include/purehermes", dirs_exist_ok=True
    )
    patched = target / interpreter
    if patched.read_text() != content:
        patched.write_text(content)
    return target


if __name__ == "__main__":
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=pathlib.Path)
    parser.add_argument("target", type=pathlib.Path)
    parser.add_argument("--version", type=int, default=99, choices=SUPPORTED_VERSIONS)
    args = parser.parse_args()
    stage(args.source, args.target, args.version)
