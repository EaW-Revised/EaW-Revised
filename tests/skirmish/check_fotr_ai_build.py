#!/usr/bin/env python3
"""Check the 3600-tick FotR skirmish AI report and its plan trace (#8727)."""

import argparse
import json
from pathlib import Path


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path)
    parser.add_argument("trace", type=Path)
    args = parser.parse_args()
    report = json.loads(args.report.read_text(encoding="utf-8"))
    trace = json.loads(args.trace.read_text(encoding="utf-8"))
    assert report["ticks"] == 3600 and trace["ticks"] == 3600
    assert report["commands"].get("foc.buy", 0) > 0, "AI did not queue a purchase"
    plan = "TACTICAL_MULTIPLAYER_BUILD_SPACE_UNITS_GENERIC"
    assert any(row["event"] == "buy" and row["goal"].upper() == plan
               for row in trace["plans"]), "unit-build plan did not queue a purchase"
    print("FotR unit-build plan queued a purchase by tick 3600")


if __name__ == "__main__":
    main()
