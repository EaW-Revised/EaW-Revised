"""Start an installed campaign and require its own start script to have given every listed player ships and ground forces."""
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
    parser.add_argument("--factions", type=int, required=True, help="how many players must hold ships and ground forces")
    parser.add_argument("--builders", type=int, required=True, help="how many of them must hold ground buildings")
    parser.add_argument("--ticks", type=int, default=300)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--game-root", default=os.environ.get("EAWR_EAW_GAME_ROOT"))
    parser.add_argument("--mod-root", type=Path)
    args = parser.parse_args()
    if not args.game_root:
        print("SKIP: installed campaign start needs EAWR_EAW_GAME_ROOT")
        return 77
    mod = args.mod_root
    if mod is None:
        mirror = os.environ.get("EAWR_REMAKE_MOD_ROOT")
        if not mirror:
            print("SKIP: installed campaign start needs the mod mirror")
            return 77
        mod = Path(mirror).parent / args.mod_id
    if not mod.is_dir():
        print(f"FAIL: required mod {args.mod_id} is absent", file=sys.stderr)
        return 1
    args.out.mkdir(parents=True, exist_ok=True)
    report, log = args.out / "report.json", args.out / "session.log"
    report.unlink(missing_ok=True)
    command = [args.program, "--galactic", args.campaign, "--game-root", args.game_root, "--mod-root", str(mod),
               "--live", str(args.ticks), "--live-ai", "on", "--seed", "0", "--workers", "4", "--census-out", str(report)]
    try:
        with log.open("w", encoding="utf-8") as output:
            done = subprocess.run(command, stdout=output, stderr=subprocess.STDOUT, timeout=800)
        if done.returncode:
            raise ValueError(f"headless exited {done.returncode}")
        facts = json.loads(report.read_text(encoding="utf-8"))["facts"]
        ended = [row for row in facts["story_script_faults"]
                 if row.startswith(("EAWR-SCRIPT-0204", "EAWR-SCRIPT-0205", "EAWR-SCRIPT-0208"))]
        if ended:
            raise ValueError(f"a limit of ours ended a story script: {ended}")
        rows = facts["live_holdings"]
        held = [player for player, row in rows.items() if row["ships"] and row["landed"]]
        built = [player for player in held if rows[player]["ground_structures"]]
        if len(held) != args.factions or len(built) != args.builders:
            raise ValueError(f"{len(held)} players hold ships and ground forces, {len(built)} of them buildings; "
                             f"wanted {args.factions} and {args.builders}: {rows}")
    except (OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {args.campaign}: {error}; evidence: {args.out}", file=sys.stderr)
        return 1
    print(f"PASS: {args.campaign}: {rows}; evidence: {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
