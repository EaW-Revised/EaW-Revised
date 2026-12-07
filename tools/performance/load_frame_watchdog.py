#!/usr/bin/env python3
"""Fail a real-window load trace when the main loop misses its frame budget.

Input is a CSV from a normal SceneTree process observer with columns frame,
wall_ms, loading and ready. Unlike a post-draw signal, the observer is not
resumed by forced rendering inside a single blocked main-loop callback.
"""
from __future__ import annotations

import argparse
import csv
import math
from pathlib import Path


def check(rows: list[dict[str, str]], budget_ms: float = 100.0) -> tuple[float, int, int]:
    if not math.isfinite(budget_ms) or budget_ms <= 0:
        raise ValueError("budget must be finite and positive")
    previous_frame = -1
    loading = False
    samples: list[tuple[float, int]] = []
    for row in rows:
        frame = int(row["frame"])
        wall = float(row["wall_ms"])
        shown = int(row["loading"])
        ready = int(row["ready"])
        if frame != previous_frame + 1 or not math.isfinite(wall) or wall < 0 or shown not in (0, 1) or ready not in (0, 1):
            raise ValueError("invalid, missing or unordered frame sample")
        previous_frame = frame
        if ready and not shown:
            raise ValueError("ready sample has no loading screen")
        if shown:
            loading = True
        if loading:
            # Include the first ready frame: its interval covers work following
            # the preceding loading frame, including a final blocking call.
            samples.append((wall, frame))
        if loading and ready:
            break
        if loading and not shown:
            raise ValueError("loading screen disappeared before ready")
    else:
        raise ValueError("no complete loading interval ending in ready")
    if len(samples) < 2:
        raise ValueError("not enough loading frames to establish coverage")
    maximum, frame = max(samples)
    if maximum > budget_ms:
        raise ValueError(f"load frame {frame} took {maximum:.3f} ms (budget {budget_ms:.3f} ms)")
    return maximum, frame, len(samples)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--budget-ms", type=float, default=100.0)
    args = parser.parse_args()
    try:
        with args.trace.open(encoding="utf-8-sig", newline="") as stream:
            maximum, frame, count = check(list(csv.DictReader(stream)), args.budget_ms)
    except (OSError, KeyError, TypeError, ValueError) as error:
        print(f"FAIL: {error}")
        return 1
    print(f"PASS: {count} load frames, max {maximum:.3f} ms at frame {frame} (budget {args.budget_ms:.3f} ms)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
