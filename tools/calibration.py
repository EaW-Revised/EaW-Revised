"""Generate, run, join and score space auto-resolve calibration fights. See calibration.md."""

import argparse
from collections import defaultdict
from contextlib import contextmanager
from fractions import Fraction
import hashlib
from itertools import product
import json
from pathlib import Path
import re
from statistics import median
import subprocess
import sys
import time


def encode(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False, allow_nan=False)


def digest(value):
    return hashlib.sha256(encode(value).encode()).hexdigest()


def read(path):
    with path.open(encoding="utf-8") as stream:
        return [json.loads(line) for line in stream]


def save(path, rows):
    # A kill can leave a temporary file but never half a fight in the checkpoint.
    temp = path.with_name(path.name + ".tmp")
    with temp.open("w", encoding="utf-8", newline="\n") as out:
        for row in rows:
            print(encode(row), file=out)
    temp.replace(path)


def balance(left, right, odds):
    """Minimize relative cost-ratio error, breaking ties towards small battles."""
    def maximum(unit):
        return 1 if unit["hero"] or unit["station"] else 16 // unit.get("size", 1)

    # For each right count only the two neighbours of the ideal left count
    # can win. Use integer arithmetic even for very expensive modded ships.
    candidates = []
    for b in range(1, maximum(right) + 1):
        target = b * right["cost"] * odds.numerator
        step = left["cost"] * odds.denominator
        a = min(maximum(left), max(1, (target + (step - 1) // 2) // step))
        candidates.append((Fraction(abs(a * step - target), target), a + b, a, b))
    return min(candidates)


def mixture(profiles, seed):
    """Choose one type per distinct category mask, up to three masks."""
    masks = sorted(profiles, key=lambda mask: digest([seed, mask]))[:3]
    picks = [profiles[mask][seed % len(profiles[mask])] for mask in masks]
    return dict(names=[u["name"] for u in picks], size=len(picks), cost=sum(u["cost"] for u in picks),
                hero=any(u["hero"] for u in picks), station=False)


def matchup(lhs, rhs, odds, seed):
    """Keep the seeded pairing when close, otherwise reconsider both fleets."""
    def rotated(pool, start):
        return [pool[(start + j) % len(pool)] for j in range(min(32, len(pool)))]

    left = rotated(lhs, seed)
    right = rotated(rhs, seed // len(lhs))
    best = None
    for attacker in left:
        for defender in right:
            rank = balance(attacker, defender, odds)
            if best is None or rank < best[0]:
                best = rank, attacker, defender
        if best[0][0] <= Fraction(1, 20):
            break
    (_, _, a, b), attacker, defender = best
    return attacker, defender, a, b


def generate(catalog):
    # Training variants can inherit the full price and abilities of a live unit.
    variant = re.compile(r"(?:^|[^a-z])(?:tutorial|training|death[_ -]?clone|prop)(?:[^a-z]|$)", re.I)
    # Use the same category classification as auto_resolve_is_superweapon.
    # Planet-targeted weapons cannot stand in for ordinary mobile fleets.
    units = sorted((u for u in catalog["types"] if not variant.search(u["name"])
                    and not any(category.casefold() == "super" for category in u["categories"])),
                   key=lambda u: (u["cost"], u["name"]))
    mobile = [u for u in units if not u["station"]]
    if not mobile:
        raise ValueError("no priced mobile space units")
    categories = defaultdict(list)
    profiles = defaultdict(list)
    for unit in mobile:
        mask = tuple(sorted(set(unit["categories"])))
        if mask:
            profiles[mask].append(unit)
        for category in mask:
            categories[category].append(unit)
    # Group by matchup family. Keep the actual category pair and requested odds
    # too, even where indivisible or unique ships prevent the exact price ratio.
    pairs = list(product(sorted(categories), repeat=2))
    special = {key: [u for u in units if u[key] and (key == "station" or not u["station"])]
               for key in ("station", "hero", "carrier")}
    groups = [key for key, pool in special.items() if pool]
    # Allocate at least four fights per special family and cover every ordered pair.
    mixed = 264 if len(profiles) >= 2 else 0
    size = max(800 if mixed else 600, ((len(pairs) + mixed + 4 * len(groups) + 3) // 4) * 4)
    special_count = min(40 * len(groups), size - mixed - len(pairs))
    ordinary = size - mixed - special_count
    rows = []
    for i in range(size):
        index = i if i < ordinary else i - ordinary
        pair = None
        if pairs and i < ordinary:
            repeat, offset = divmod(index, len(pairs))
            pair = pairs[(offset + repeat) % len(pairs)]
        seed = int(digest([catalog["data"], i])[:12], 16)
        if i >= size - mixed:
            index = i - (size - mixed)
            group = "mixed"
            lhs = [mixture(profiles, seed - j) for j in range(8)]
            rhs = [mixture(profiles, seed + j) for j in range(1, 9)]
        elif i >= ordinary:
            group = groups[index * len(groups) // special_count]
            lhs, rhs = mobile, special[group]
        elif pair:
            lhs, rhs = (categories[c] for c in pair)
        else:
            lhs = rhs = mobile
        # Rotate odds between repeats and across blocks so every fourth id
        # samples all odds, even for four or sixteen category pairs.
        odds = (Fraction(1), Fraction(3, 2), Fraction(2), Fraction(4))[(index + index // 4) % 4]
        if i < ordinary:
            group = "1.5:1" if odds == Fraction(3, 2) else str(odds) + ":1"
        left, right, a, b = matchup(lhs, rhs, odds, seed)
        rows.append({"id": i, "data": catalog["data"], "held_out": i % 4 == 3, "group": group,
                     "categories": pair, "odds": str(odds), "seeds": [seed + j for j in range(3)],
                     "rosters": [unit["names"] * n if group == "mixed" else [unit["name"]] * n
                                 for unit, n in ((left, a), (right, b))],
                     "value": [left["cost"] * a, right["cost"] * b]})
    return rows


@contextmanager
def engine(args, mode):
    command = [args.exe, "--calibration", mode, "--game-root", args.game_root]
    if args.mod_root:
        command.extend(["--mod-root", args.mod_root])
    if mode == "fight":
        command.extend(["--workers", str(args.workers), "--ticks", str(args.ticks)])
    with subprocess.Popen(command, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          text=True, encoding="utf-8") as process:
        def receive():
            line = process.stdout.readline()
            if not line:
                raise ValueError("sim_headless stopped before returning a result")
            return json.loads(line)

        def ask(seed, rosters):
            print(encode([seed, *rosters]), file=process.stdin, flush=True)
            return receive()

        try:
            yield receive(), ask
            process.stdin.close()
            if process.wait():
                raise ValueError("sim_headless failed")
        finally:
            if process.poll() is None:
                process.terminate()


STOCK_SEEDS = tuple(range(1, 17))


def stock_predictions(fights, ask):
    # Run a whole slice under one prepared campaign before changing its seed.
    # The C++ adapter creates fresh battle state for every request.
    wins = [[0, 0] for _ in fights]
    losses = [[0, 0] for _ in fights]
    for seed in STOCK_SEEDS:
        for i, fight in enumerate(fights):
            answer = ask(seed, fight["rosters"])
            for side in (0, 1):
                wins[i][side] += answer["winner"] == side + 1
                losses[i][side] += answer["lost"][side]
    n = len(STOCK_SEEDS)
    for fight, (left, right), lost in zip(fights, wins, losses):
        yield dict(id=fight["id"], campaign_seeds=list(STOCK_SEEDS), win_share=[left / n, right / n],
                   winner=1 if left > right else 2 if right > left else 0,
                   lost=[value / n for value in lost])


def validate(row, fights):
    key = row["id"]
    if not isinstance(key, int) or not 0 <= key < len(fights):
        raise ValueError(f"unknown fight {key}")
    fight = fights[key]
    if row["data"] != fight["data"]:
        raise ValueError(f"wrong data at {key}")
    if row["mode"] == "stock":
        if row.get("campaign_seeds") != list(STOCK_SEEDS) or len(row["win_share"]) != 2:
            raise ValueError(f"incomplete stock prediction at {key}")
        return
    if [run["seed"] for run in row["runs"]] != fight["seeds"]:
        raise ValueError(f"wrong seeds at {key}")
    for run in row["runs"]:
        if not 0 < run["ticks"] <= row["limit"] or not run["state"] or len(run["survivors"]) != 2:
            raise ValueError(f"incomplete simulation at {key}")
        for field in ("first_damage_tick", "first_loss_tick", "closest_tick"):
            tick = run[field]
            start = 0 if field == "closest_tick" else 1
            if tick is not None and (type(tick) is not int or not start <= tick <= run["ticks"]):
                raise ValueError(f"invalid {field} at {key}")
        distance = run["closest_distance_raw"]
        if ((distance is None) != (run["closest_tick"] is None) or
                distance is not None and (type(distance) is not int or distance < 0)):
            raise ValueError(f"invalid closest approach at {key}")
        for roster, survivors in zip(fight["rosters"], run["survivors"]):
            if sorted(set(survivors)) != survivors or any(i < 0 or i >= len(roster) for i in survivors):
                raise ValueError(f"invalid survivors at {key}")


def index(rows, manifest, mode):
    result = {}
    identity = None
    for row in rows:
        key = row["id"]
        if row["list"] != manifest or row["mode"] != mode:
            raise ValueError(f"wrong list or mode at {key}")
        current = row["version"], row["data"], row["limit"]
        if identity is not None and current != identity:
            raise ValueError("mixed versions, data or tick limits")
        identity = current
        if result.setdefault(key, row) != row:
            raise ValueError(f"conflicting duplicate {key}")
    return result


def run(args, fights, manifest):
    mode = args.command
    selected = fights[args.start:args.start + args.count]
    if args.start < 0 or args.count <= 0 or len(selected) != args.count:
        raise ValueError("slice outside list")
    done = index(read(args.out) if args.out.exists() else [], manifest, mode)
    for row in done.values():
        validate(row, fights)
    with engine(args, mode) as (catalog, ask):
        common = {"list": manifest, "mode": mode, "version": catalog["version"],
                  "data": catalog["data"], "limit": args.ticks if mode == "fight" else None}
        if any(any(row[k] != v for k, v in common.items()) for row in done.values()):
            raise ValueError("checkpoint belongs to another run")
        pending = [fight for fight in selected if fight["id"] not in done]
        if any(fight["data"] != catalog["data"] for fight in pending):
            raise ValueError("loaded data differs from list")

        def checkpoint(rows):
            for outcome in rows:
                row = dict(common, **outcome)
                validate(row, fights)
                done[row["id"]] = row
            save(args.out, (done[k] for k in sorted(done)))

        if mode == "stock":
            for offset in range(0, len(pending), 32):
                batch = pending[offset:offset + 32]
                start = time.monotonic()
                checkpoint(stock_predictions(batch, ask))
                print(f"stock {len(batch)} fights {time.monotonic() - start:.3f} s", file=sys.stderr)
            return
        for fight in pending:
            start = time.monotonic()
            runs = [dict(ask(seed, fight["rosters"]), seed=seed) for seed in fight["seeds"]]
            elapsed = time.monotonic() - start
            checkpoint([dict(id=fight["id"], runs=runs)])
            print(f"fight {fight['id']} {elapsed:.3f} s", file=sys.stderr)


def metrics(samples):
    correct = decisive = 0
    errors = [0.0, 0.0]
    for fight, runs, answer in samples:
        values = fight["value"]
        for row in [*runs, answer]:
            if (row["winner"] not in (0, 1, 2) or len(row["lost"]) != 2 or
                    not all(0 <= loss <= total for loss, total in zip(row["lost"], values))):
                raise ValueError(f"invalid outcome for {fight['id']}")
        for side in (1, 2):
            if sum(r["winner"] == side for r in runs) * 5 >= 4 * len(runs):
                decisive += 1
                correct += answer["winner"] == side
        for side in (0, 1):
            mean = sum(r["lost"][side] for r in runs) / len(runs)
            errors[side] += 100 * abs(mean - answer["lost"][side]) / values[side]
    accuracy = f"{100 * correct / decisive:.2f}%" if decisive else "n/a"
    loss = " ".join(f"{e / len(samples):.2f}" for e in errors) if samples else "n/a n/a"
    return f"{len(samples)} {correct}/{decisive} {accuracy} {loss}"


def durations(samples):
    lengths = sorted(run["ticks"] - run["first_damage_tick"]
                     for _, runs, _ in samples for run in runs if run["first_damage_tick"] is not None)
    if not lengths:
        return "n/a n/a"
    return f"{median(lengths):g} {lengths[(9 * len(lengths) - 1) // 10]}"


def score(args, fights, manifest):
    results = index(read(args.results), manifest, "fight")
    answers = {}
    for answer in read(args.answers):
        if answer["list"] != manifest or answer["id"] in answers:
            raise ValueError("foreign or duplicate solver answer")
        answers[answer["id"]] = answer
    if not results or not results.keys() <= answers.keys():
        raise ValueError("need results and a solver answer for every simulated fight")
    subsets = defaultdict(list)
    at_limit = []
    timeouts = total = 0
    for key, row in sorted(results.items()):
        validate(row, fights)
        fight = fights[key]
        for run in row["runs"]:
            total += 1
            if run["ticks"] == row["limit"]:
                timeout = all(run["survivors"])
                timeouts += timeout
                outcome = "timeout" if timeout else "decided" if run["winner"] else "draw"
                at_limit.append(f"limit id={key} seed={run['seed']} closest_tick={encode(run['closest_tick'])} "
                                f"closest_distance_raw={encode(run['closest_distance_raw'])} {outcome}")
        for group in ("all", fight["group"]):
            subsets[fight["held_out"], group].append((fight, row["runs"], answers[key]))
    print("targets: winner >=85% on >=80% decisions, mean absolute loss error <=15 points per side")
    print("split group fights correct/decisive accuracy left_pp right_pp post_damage_median post_damage_p90")
    for held, label in ((False, "training"), (True, "held-out")):
        for group in ["all", *sorted({f["group"] for f in fights})]:
            samples = subsets[held, group]
            print(label, group, metrics(samples), durations(samples))
    print(f"timeouts {timeouts}/{total} runs")
    for line in at_limit:
        print(line)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    for mode in ("generate", "fight", "stock", "join", "score"):
        sub = commands.add_parser(mode)
        sub.add_argument("list", type=Path)
        if mode in ("generate", "fight", "stock"):
            sub.add_argument("--exe", default="sim_headless")
            sub.add_argument("--game-root", required=True)
            sub.add_argument("--mod-root")
        if mode in ("fight", "stock", "join"):
            sub.add_argument("out", type=Path)
        if mode in ("fight", "stock"):
            sub.add_argument("--start", type=int, default=0)
            sub.add_argument("--count", type=int, default=1)
        if mode == "fight":
            sub.add_argument("--ticks", type=int, default=18000)
            sub.add_argument("--workers", type=int, choices=[1, 2, 4, 8], default=1)
        if mode == "join":
            sub.add_argument("slices", nargs="+", type=Path)
        if mode == "score":
            sub.add_argument("results", type=Path)
            sub.add_argument("answers", type=Path)
    args = parser.parse_args()
    if hasattr(args, "out") and args.list.resolve() == args.out.resolve():
        parser.error("output would replace the fight list")
    if args.command == "generate":
        with engine(args, "catalog") as (catalog, _):
            save(args.list, generate(catalog))
        return
    fights = read(args.list)
    if not fights or any(f["id"] != i or f["held_out"] != (i % 4 == 3) or
                         len(set(f["seeds"])) != 3 or len(f["seeds"]) != 3 for i, f in enumerate(fights)):
        raise ValueError("invalid fight list")
    manifest = digest(fights)
    if args.command == "join":
        rows = [row for path in args.slices for row in read(path)]
        if not rows or rows[0]["mode"] not in ("stock", "fight"):
            raise ValueError("expected nonempty fight or stock slices")
        joined = index(rows, manifest, rows[0]["mode"])
        for row in joined.values():
            validate(row, fights)
        save(args.out, (joined[k] for k in sorted(joined)))
    elif args.command == "score":
        score(args, fights, manifest)
    else:
        run(args, fights, manifest)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, IndexError, TypeError) as error:
        sys.exit(f"calibration: {error}")
