#!/usr/bin/env python3
"""Run every committed replay on several sim_headless builds and compare them tick by tick (#1985, MPS-8).

    python tools/replay_compiler_matrix.py --build gcc=out/build/linux-x64-gcc/apps/sim_headless/sim_headless \\
        --build clang=out/build/linux-x64-clang/apps/sim_headless/sim_headless --out out/replay-matrix

Each build runs each valid committed replay at 1 and 8 workers. Every state hash row, and for tactical replays every
event and snapshot row, must equal the first build's run at the first worker count. OUT/matrix.json holds the result
per replay, with the first divergent tick of every run that differs; the raw traces stay beside it.

Agreement alone is not enough, because every build can be wrong in the same way: each run must write one hash row per
tick of the replay header, and the hashes must equal the committed *.hashes.csv where there is one.

A replay of installed content needs --game-root. Without it that replay is reported as "needs game data", and only if
every run refuses it for that reason. Any other nonzero exit, a missing trace or a missing row is a failure. A
replay without ticks is reported as "no ticks": its trace is only a header, which proves nothing about the state.

The replays in WITHOUT_TABLES were recorded with tables that only their C++ test supplies (motion profiles, hull
damage). sim_headless runs them without those tables, so their hashes differ from the committed ones on every build.
Only these may differ; they are still compared and marked with "pins": "differ", and do not cover those rules.

Exit code: 0 when all compared replays agree, 1 on a divergence or a failed run, 2 on a wrong command line.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent / "common"))
import hidden_console  # noqa: E402

hidden_console.install()
sys.path.insert(0, str(Path(__file__).resolve().parent))
from compare_replay_hashes import galactic_cases, read_rows, required_bytes  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
NEEDS_GAME_DATA = "--game-root is required"  # sim_headless, for a match identity or content that is not built in
WITHOUT_TABLES = {f"replay/fixtures/{name}.eawr-replay" for name in (
    "tactical-durability", "tactical-motion", "tactical-motion-blocked", "tactical-motion-clipped")}
NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9_-]*")


def discover(tests: Path) -> dict[str, Path]:
    """Every committed valid replay, by its path below TESTS. The mutated files are inputs a reader must refuse."""
    replays = {path.relative_to(tests).as_posix(): path
               for pattern in ("*.eawr-replay", "*.eawr-gcreplay") for path in tests.rglob(pattern)
               if "mutated" not in path.name}
    # A corpus names its cases, so a fixture that went missing is an error and not a smaller matrix.
    for manifest in tests.glob("galactic/fixtures/*corpus/manifest.json"):
        galactic_cases(manifest.parent)
    if not replays:
        raise ValueError(f"no committed replays below {tests}")
    return dict(sorted(replays.items()))


def trace_kinds(replay: Path) -> tuple[str, ...]:
    head = replay.read_bytes()[:10]
    if len(head) < 10:
        raise ValueError(f"{replay}: no replay header")
    if replay.suffix == ".eawr-gcreplay" or struct.unpack_from("<H", head, 8)[0] == 1:
        return ("hashes",)  # the galactic and v1 readers write no event or snapshot trace
    return ("hashes", "events", "snapshots")


def final_tick_count(replay: Path) -> int:
    """The header's tick count; formats 6 and 7 have a wider header size field in front of it."""
    data = replay.read_bytes()[:96]
    if len(data) < 96:
        raise ValueError(f"{replay}: no replay header")
    galactic = replay.suffix == ".eawr-gcreplay"
    offset = 88 if galactic else 42 if struct.unpack_from("<H", data, 8)[0] in (6, 7) else 40
    return struct.unpack_from("<Q", data, offset)[0]


def run(program: Path, replay: Path, prefix: Path, workers: int, game_root: Path | None, timeout: float) -> dict:
    """One replay on one build: {"traces": {kind: path}}, {"needs_game_data": True} or {"error": text}."""
    prefix.parent.mkdir(parents=True, exist_ok=True)
    traces = {kind: prefix.with_name(f"{prefix.name}.{kind}.csv") for kind in trace_kinds(replay)}
    for path in traces.values():
        path.unlink(missing_ok=True)  # no output of an earlier run can count as evidence
    galactic = replay.suffix == ".eawr-gcreplay"
    command = [str(program), "--galactic-replay" if galactic else "--replay", str(replay), "--workers", str(workers),
               "--hash-out", str(traces["hashes"])]
    if "events" in traces:
        command += ["--events-out", str(traces["events"]), "--snapshot-out", str(traces["snapshots"])]
    try:
        done = subprocess.run(command, capture_output=True, text=True, errors="replace", timeout=timeout)
        # Only a replay that asks for the installation gets it: it would replace the tables of the synthetic ones.
        if done.returncode and game_root is not None and NEEDS_GAME_DATA in done.stderr:
            command += ["--game-root", str(game_root)]
            done = subprocess.run(command, capture_output=True, text=True, errors="replace", timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as error:
        return {"error": str(error)}
    if done.returncode:
        text = (done.stdout + done.stderr).strip()
        if game_root is None and NEEDS_GAME_DATA in text:
            return {"needs_game_data": True}
        return {"error": f"exit {done.returncode}: {text[-2000:]}"}
    try:
        rows, ticks = len(read_rows(traces["hashes"])), final_tick_count(replay)
        if rows != ticks:
            raise ValueError(f"{rows} hash rows for a replay of {ticks} ticks")
        for path in traces.values():
            required_bytes(path)
    except ValueError as error:
        return {"error": str(error)}
    return {"traces": traces}


def first_difference(kind: str, expected: Path, actual: Path) -> dict | None:
    """The first row that differs, with its tick; a trace that ends early differs at the first row it lacks."""
    left, right = (required_bytes(path).decode("utf-8").splitlines() for path in (expected, actual))
    for index in range(max(len(left), len(right))):
        rows = [lines[index] if index < len(lines) else None for lines in (left, right)]
        if rows[0] != rows[1]:
            ticks = [int(row.split(",", 1)[0]) for row in rows if row and row.split(",", 1)[0].isdigit()]
            return {"trace": kind, "tick": min(ticks, default=None), "expected": rows[0], "actual": rows[1]}
    return None


def judge(name: str, replay: Path, results: dict[tuple[str, int], dict]) -> dict:
    """The verdict on one replay from its runs, the first of which is the reference."""
    errors = [{"build": build, "workers": workers, "error": result["error"]}
              for (build, workers), result in results.items() if "error" in result]
    refused = [key for key, result in results.items() if "needs_game_data" in result]
    if refused and not errors and len(refused) < len(results):
        errors = [{"build": build, "workers": workers, "error": "asked for game data, but other runs did not"}
                  for build, workers in refused]
    if errors:
        return {"status": "failed", "errors": errors}
    if refused:
        return {"status": "needs game data"}
    reference, *others = results
    expected = results[reference]["traces"]
    divergences = []
    for key in others:
        found = [difference for kind, path in expected.items()
                 if (difference := first_difference(kind, path, results[key]["traces"][kind]))]
        if found:
            # An event or snapshot row can differ a tick before the state hash does.
            first = min(found, key=lambda item: item["tick"] if item["tick"] is not None else -1)
            divergences.append({"build": key[0], "workers": key[1], "first_divergent_tick": first["tick"],
                                "differences": found})
    rows = read_rows(expected["hashes"])
    ticks = len(rows)
    pins = replay.with_name(replay.stem + ".hashes.csv")
    verdict = {"status": "agree" if ticks else "no ticks", "ticks": ticks, "pins": "none"}
    if pins.exists():
        committed = read_rows(pins)
        verdict["pins"] = "match" if committed == rows else "differ"
        if committed != rows and name not in WITHOUT_TABLES:
            tick = next((ours[0] for ours, theirs in zip(rows, committed) if ours != theirs),
                        min(ticks, len(committed)) + 1)
            verdict |= {"status": "failed", "errors": [{
                "build": reference[0], "workers": reference[1],
                "error": f"differs from the committed hashes {pins.name}, first at tick {tick}"}]}
    if divergences:
        verdict |= {"status": "diverged", "divergences": divergences}
    return verdict


def matrix(builds: dict[str, Path], replays: dict[str, Path], out: Path, workers: tuple[int, ...],
           game_root: Path | None = None, jobs: int = 1, timeout: float = 600) -> dict:
    keys = [(build, count) for build in builds for count in workers]
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        runs = {(name, build, count): pool.submit(run, builds[build], replay, out / build / f"{name}.workers-{count}",
                                                  count, game_root, timeout)
                for name, replay in replays.items() for build, count in keys}
        fixtures = {name: judge(name, replay, {key: runs[(name, *key)].result() for key in keys})
                    for name, replay in replays.items()}
    summary: dict[str, int] = {}
    for fixture in fixtures.values():
        summary[fixture["status"]] = summary.get(fixture["status"], 0) + 1
    return {"schema": 1, "reference": {"build": keys[0][0], "workers": keys[0][1]}, "workers": list(workers),
            "builds": {name: {"program": str(path), "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}
                       for name, path in builds.items()},
            "summary": dict(sorted(summary.items())), "fixtures": fixtures}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build", action="append", required=True, metavar="NAME=SIM_HEADLESS",
                        help="a build to compare; give at least two, the first is the reference")
    parser.add_argument("--out", type=Path, required=True, help="directory for matrix.json and the traces")
    parser.add_argument("--workers", default="1,8", help="worker counts, comma separated (default 1,8)")
    parser.add_argument("--game-root", type=Path, help="installed game, for the replays of installed content")
    parser.add_argument("--tests", type=Path, default=ROOT / "tests", help="tree with the committed replays")
    parser.add_argument("--jobs", type=int, default=1, help="replays at once (default 1)")
    parser.add_argument("--timeout", type=float, default=600, help="seconds for one run (default 600)")
    args = parser.parse_args(argv)
    report = args.out / "matrix.json"
    report.unlink(missing_ok=True)  # a run that is refused or stops early must not leave the last result behind
    builds: dict[str, Path] = {}
    for value in args.build:
        name, _, program = value.partition("=")
        if not NAME.fullmatch(name) or not program:
            parser.error(f"--build needs NAME=PATH, got {value!r}")
        if name in builds:
            parser.error(f"build {name!r} is given twice")
        if not Path(program).is_file():
            parser.error(f"{program} does not exist")
        builds[name] = Path(program).resolve()
    if len(builds) < 2:
        parser.error("give at least two builds")
    if len({hashlib.sha256(path.read_bytes()).digest() for path in builds.values()}) != len(builds):
        parser.error("two of the builds are the same program, which would always agree")
    try:
        workers = tuple(int(value) for value in args.workers.split(","))
    except ValueError:
        parser.error("--workers needs numbers")
    if min(workers) < 1 or len(set(workers)) != len(workers) or args.jobs < 1:
        parser.error("worker counts must be different positive numbers, and --jobs positive")
    try:
        replays = discover(args.tests)
    except ValueError as error:
        print(f"replay matrix: FAIL {error}", file=sys.stderr)
        return 1
    result = matrix(builds, replays, args.out, workers, args.game_root, args.jobs, args.timeout)
    report.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    for name, fixture in result["fixtures"].items():
        for error in fixture.get("errors", ()):
            print(f"replay matrix: FAIL {name}: {error['build']}, {error['workers']} workers: {error['error']}")
        for row in fixture.get("divergences", ()):
            print(f"replay matrix: FAIL {name}: {row['build']}, {row['workers']} workers: first divergent tick "
                  f"{row['first_divergent_tick']} ({', '.join(item['trace'] for item in row['differences'])})")
        if fixture["status"] in ("needs game data", "no ticks"):
            print(f"replay matrix: not compared, {fixture['status']}: {name}")
        if fixture.get("pins") == "differ" and name in WITHOUT_TABLES:
            print(f"replay matrix: compared without the tables of its committed hashes: {name}")
    counts = ", ".join(f"{count} {status}" for status, count in result["summary"].items())
    unpinned = [name for name, fixture in result["fixtures"].items()
                if fixture["status"] == "agree" and fixture["pins"] == "none"]
    if unpinned:
        print(f"replay matrix: no committed hashes, so only compared with each other: {', '.join(unpinned)}")
    print(f"replay matrix: {' / '.join(builds)} at {args.workers} workers: {counts}")
    if not result["summary"].get("agree"):
        print("replay matrix: FAIL no replay was compared")
        return 1
    return int(bool(result["summary"].get("diverged") or result["summary"].get("failed")))


if __name__ == "__main__":
    raise SystemExit(main())
