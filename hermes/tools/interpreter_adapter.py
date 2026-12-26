"""Stage the checked interpreter adapter for the pinned HBC 99 source."""

import pathlib
import shutil

HERMES = pathlib.Path(__file__).resolve().parents[1]

SITES = (
    (
        '#include "Interpreter-internal.h"\n',
        '#include "Interpreter-internal.h"\n'
        '#include "PureHermesAdapter/InterpreterHooks.inc"\n',
    ),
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
    (
        "        PROFILER_EXIT_FUNCTION(curCodeBlock);\n"
        "\n#ifdef HERMES_MEMORY_INSTRUMENTATION\n"
        "        runtime.popCallStack();\n"
        "#endif\n\n"
        "        // Store the return value.\n"
        "        res = O1REG(Ret);\n",
        "        if (::purehermes::InterpreterAccess::active()) {\n"
        "          CAPTURE_IP_ASSIGN(auto hooked, ::purehermes::InterpreterAccess::after(\n"
        "              runtime, curCodeBlock, FRAME, O1REG(Ret)));\n"
        "          if (hooked == ExecutionStatus::EXCEPTION) goto exception;\n"
        "          res = *hooked;\n"
        "        } else {\n"
        "          res = O1REG(Ret);\n"
        "        }\n\n"
        "        PROFILER_EXIT_FUNCTION(curCodeBlock);\n"
        "\n#ifdef HERMES_MEMORY_INSTRUMENTATION\n"
        "        runtime.popCallStack();\n"
        "#endif\n",
    ),
)


def stage(source: pathlib.Path, target: pathlib.Path) -> pathlib.Path:
    interpreter = pathlib.Path("lib/VM/Interpreter.cpp")
    content = (source / interpreter).read_text()
    for anchor, replacement in SITES:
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
    shutil.copy2(
        HERMES / "adapter/InterpreterHooks.inc", adapter / "InterpreterHooks.inc"
    )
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
    args = parser.parse_args()
    stage(args.source, args.target)
