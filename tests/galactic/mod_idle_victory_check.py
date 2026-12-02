"""Run an installed campaign unattended and require its victory monitor to stay active."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--program", required=True)
    parser.add_argument("--mod-id", required=True)
    parser.add_argument("--campaign", required=True)
    parser.add_argument("--ticks", type=int, default=9000, help="the galactic frames of idle time to reach")
    parser.add_argument("--tick-cap", type=int, default=0, help="most ticks the run may take (default: three times --ticks)")
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--game-root", default=os.environ.get("EAWR_EAW_GAME_ROOT"))
    parser.add_argument("--mod-root", type=Path)
    args = parser.parse_args()
    if not args.game_root:
        print("SKIP: installed idle campaign needs EAWR_EAW_GAME_ROOT")
        return 77
    mod = args.mod_root
    if mod is None:
        mirror = os.environ.get("EAWR_REMAKE_MOD_ROOT")
        if not mirror:
            print("SKIP: installed idle campaign needs the mod mirror")
            return 77
        mod = Path(mirror).parent / args.mod_id
    if not mod.is_dir():
        print(f"FAIL: required mod {args.mod_id} is absent", file=sys.stderr)
        return 1
    if args.ticks <= 0:
        parser.error("--ticks must be positive")
    args.out.mkdir(parents=True, exist_ok=True)
    report = args.out / "report.json"
    log = args.out / "session.log"
    report.unlink(missing_ok=True)
    cap = args.tick_cap or args.ticks * 3
    # The idle interval is measured on the galactic clock: tactical battles advance ticks but not galactic frames.
    command = [args.program, "--galactic", args.campaign, "--game-root", args.game_root,
               "--mod-root", str(mod), "--live", str(cap), "--live-galactic-frames", str(args.ticks), "--live-ai", "on",
               "--seed", str(args.seed), "--workers", "1", "--census-out", str(report)]
    try:
        with log.open("w", encoding="utf-8") as output:
            done = subprocess.run(command, stdout=output, stderr=subprocess.STDOUT, timeout=1500)
        if done.returncode:
            raise ValueError(f"headless exited {done.returncode}")
        result = json.loads(report.read_text(encoding="utf-8"))
        stages = {row["stage"]: row for row in result["stages"]}
        live = stages["live-run"]
        facts = result["facts"]
        clock = facts.get("live_clock")
        if not live["ok"]:
            raise ValueError(f"the live run did not complete: {live['detail']}")
        if facts["seed"] != args.seed:
            raise ValueError("the requested campaign seed was not used")
        if not clock or clock["galactic_frame"] < args.ticks:
            raise ValueError(f"the tick cap {cap} ended the run before the galactic clock reached {args.ticks}: clock {clock}; {live['detail']}")
        for name in ("live-start-victory", "live-end-victory"):
            state = facts[name]
            if not state["installed"] or state["pending"]:
                raise ValueError(f"{name}: {state}")
        if "live-first-victory" in facts:
            raise ValueError(f"idle campaign registered a winner: {facts['live-first-victory']}")
    except (OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {args.campaign}: {error}; evidence: {args.out}", file=sys.stderr)
        return 1
    print(f"PASS: {args.campaign}: no pending victory after {args.ticks} idle galactic frames (clock {clock}); evidence: {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
