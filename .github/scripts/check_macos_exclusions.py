#!/usr/bin/env python3
"""Check that macOS CTest label exclusions are individually documented."""
import json
import pathlib
import re
import sys


def compare(catalog, documentation):
    actual = {test["name"] for test in catalog["tests"]}
    documented = set(re.findall(r"(?m)^- `([^`]+)`$", documentation))
    return sorted(actual - documented), sorted(documented - actual)


def main():
    document = pathlib.Path.cwd() / "docs" / "macos-testing.md"
    missing, extra = compare(json.load(sys.stdin), document.read_text(encoding="utf-8"))
    for name in missing:
        print(f"undocumented macOS exclusion: {name}")
    for name in extra:
        print(f"stale macOS exclusion: {name}")
    if missing or extra:
        return 1
    print("macOS excluded tests match the documented inventory")
    return 0


if __name__ == "__main__":
    sys.exit(main())
