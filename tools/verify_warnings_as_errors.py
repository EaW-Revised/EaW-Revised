#!/usr/bin/env python3
"""Prove that an intentionally injected project warning fails a preset build."""

from __future__ import annotations

import argparse
import os
import re
import shutil
import stat
import subprocess
import sys
from pathlib import Path


def remove_tree(path: Path) -> None:
    """shutil.rmtree that also removes read-only files, such as the git pack files under _deps on Windows.

    The same rule as tools/offload/windows_cached_compile.py, which the public export does not carry."""
    def writable_then_retry(function, name, error):
        # Only a refused deletion is tried again. Anything else, such as a link in place of the tree, stays an error.
        if function not in (os.unlink, os.rmdir):
            raise error[1] if isinstance(error, tuple) else error
        os.chmod(name, stat.S_IWRITE)
        function(name)
    if sys.version_info >= (3, 12):
        shutil.rmtree(path, onexc=writable_then_retry)
    else:
        shutil.rmtree(path, onerror=writable_then_retry)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--preset", required=True)
    parser.add_argument("--toolchain", type=Path, help="configure a cross build with this toolchain")
    parser.add_argument("--config", default="Release")
    args = parser.parse_args()

    root = args.root.resolve()
    if re.fullmatch(r"[A-Za-z0-9_-]+", args.preset) is None:
        print("preset name contains unsupported path characters", file=sys.stderr)
        return 1
    binary = root / "out" / "warning-probe" / args.preset
    if binary.exists():
        remove_tree(binary)

    configure_command = (
        ["cmake", "-S", str(root), "-B", str(binary), "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release",
         "-DEAWR_WARNINGS_AS_ERRORS=ON", "--toolchain", str(args.toolchain.resolve()),
         "-DEAWR_INJECT_PROJECT_WARNING=ON", "-DBUILD_TESTING=OFF"]
        if args.toolchain else [
            "cmake",
            "--preset",
            args.preset,
            "-B",
            str(binary),
            "-DEAWR_INJECT_PROJECT_WARNING=ON",
            "-DBUILD_TESTING=OFF",
        ])
    configure = subprocess.run(
        configure_command,
        cwd=root,
        text=True,
    )
    if configure.returncode != 0:
        print("warning probe configuration failed before compilation", file=sys.stderr)
        return 1

    build = subprocess.run(
        ["cmake", "--build", str(binary), "--config", args.config, "--target", "eawr_core"],
        cwd=root,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    print(build.stdout, end="")
    if build.returncode == 0:
        print("deliberate project warning unexpectedly compiled successfully", file=sys.stderr)
        return 1
    if "EAWR deliberate project warning probe" not in build.stdout:
        print("build failed, but the deliberate warning was not observed", file=sys.stderr)
        return 1
    print("warnings-as-errors probe passed: the deliberate project warning failed the build")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
