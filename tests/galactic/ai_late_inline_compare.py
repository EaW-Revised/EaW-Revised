#!/usr/bin/env python3
"""Async step 3 exit (the M2 gate): two campaign-gate runs, the early inline reference (whole-window adoption, body at the window's first
tick) and the late inline run (body at its last tick but one), must write the same session hash after every tick and the same result."""
import json
import pathlib
import sys


def read_trace(directory):
    path = directory / "tick-hashes.txt"
    if not path.is_file():
        raise SystemExit(f"missing per-tick hash trace: {path}")
    rows = path.read_text(encoding="ascii").splitlines()
    if not rows:
        raise SystemExit(f"empty per-tick hash trace: {path}")
    return rows


def main(argv):
    if len(argv) != 3:
        raise SystemExit("usage: ai_late_inline_compare.py <early run directory> <late run directory>")
    early_dir, late_dir = pathlib.Path(argv[1]), pathlib.Path(argv[2])
    # A filtered run can select this comparison without its two long producers (their folders never appear). An existing
    # folder with a missing trace is still a failure.
    absent = [directory.name for directory in (early_dir, late_dir) if not directory.exists()]
    if absent:
        print(f"SKIPPED: the producing run is not part of this selection (no {', '.join(absent)})")
        return 0
    early, late = read_trace(early_dir), read_trace(late_dir)
    if len(early) != len(late):
        raise SystemExit(f"the runs stepped a different number of ticks: early {len(early)}, late {len(late)}")
    for index, (a, b) in enumerate(zip(early, late)):
        if a != b:
            raise SystemExit(f"late inline differs from early inline at row {index + 1}: early {a} late {b}")
    results = [json.loads((directory / "result.json").read_text(encoding="utf-8")) for directory in (early_dir, late_dir)]
    for key in ("final_hash", "battles", "synchronized_frames", "galactic_frames"):
        if results[0].get(key) != results[1].get(key):
            raise SystemExit(f"result.json differs in {key}: early {results[0].get(key)} late {results[1].get(key)}")
    print(f"GCAI-LATE-INLINE digest_mature ticks={len(early)} every_tick_equal=true result_equal=true")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
