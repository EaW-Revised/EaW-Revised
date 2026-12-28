"""Runs `python -m unittest <module>` for CTest, or skips (exit 77, SKIP_RETURN_CODE) when a Python package the
module needs is not installed on this host.

    run_module_tests.py [--entrypoint] [--needs PIL numpy] <dotted.module> [<class> ...]

The adapter tests import the P1-12 evidence code, which needs Pillow; the CTest hosts do not all carry it.
--entrypoint runs a module's own script entry point, including legacy suites that assemble split test classes.
Class names after the module run only those classes (CASES in cmake/EawrPythonContracts.cmake)."""

import importlib.util
import subprocess
import sys

SKIP = 77


def main(argv: list[str]) -> int:
    entrypoint = bool(argv and argv[0] == "--entrypoint")
    if entrypoint:
        argv = argv[1:]
    needs: list[str] = []
    if argv and argv[0] == "--needs":
        argv = argv[1:]
        while len(argv) > 1 and not argv[0].startswith("tests."):
            needs.append(argv.pop(0))
    if not argv or (entrypoint and len(argv) != 1):
        print(__doc__)
        return 2
    missing = [name for name in needs if importlib.util.find_spec(name) is None]
    if missing:
        print(f"SKIPPED {argv[0]}: not installed here: {', '.join(missing)}")
        return SKIP
    command = [sys.executable, "-m"]
    if not entrypoint:
        command.append("unittest")
    module, *cases = argv
    return subprocess.call([*command, *([f"{module}.{case}" for case in cases] or [module])])


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
