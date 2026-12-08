#!/usr/bin/env python3
"""Print every CTest runtime skip and require an explicit reason."""
import re
import sys
import xml.etree.ElementTree as ET


REASON = re.compile(r"\bskip(?:ped)?(?:[ \t]+[^:\n]+)?:[ \t]*\S", re.IGNORECASE)


def report(path):
    root = ET.parse(path).getroot()
    missing = []
    for case in root.iter("testcase"):
        if case.find("skipped") is None:
            continue
        name = case.get("name", "<unnamed>")
        output = case.findtext("system-out", default="")
        reasons = [line.strip() for line in output.splitlines() if REASON.search(line)]
        if reasons:
            for reason in reasons:
                print(f"{name}: {reason}")
        else:
            print(f"{name}: skipped without an explicit reason", file=sys.stderr)
            missing.append(name)
    return bool(missing)


if __name__ == "__main__":
    sys.exit(report(sys.argv[1]))
