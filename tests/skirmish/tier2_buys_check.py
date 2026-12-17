"""Installed stock duel: both AIs must reach tech 2 and buy units from their tier-2 starbase (#10503).

Runs the lobby duel of ai_progression_probe (stock FoC data, Empire against Rebel) and reads its outputs:
minutes.csv (station and tech level over time), purchases.csv (every accepted AI purchase) and menus.csv (what
each starbase level offers). A purchase counts as a tier-2 buy when its type is first offered by a level-2
starbase (Skirmish_<Faction>_Star_Base_2) and by no level-1 starbase, the units a level-1 station cannot build.
The check fails when an AI stops reaching tech 2 or never buys from its tier-2 starbase, which no other
installed check asserts.
"""
import csv
import json
import re
from pathlib import Path
import subprocess
import sys

TICKS = 18000  # ten game minutes at 30 ticks a second
STATION = re.compile(r"star_base_(\d+)$", re.IGNORECASE)
# Purchases that are not units: starbase upgrades, research and structures never count as a tier-2 unit.
UNIT_CLASSES = {"fighter", "bomber", "corvette", "frigate", "capital", "hero"}


def read(path: Path) -> list[dict]:
    with path.open(newline="", encoding="utf-8") as source:
        return list(csv.DictReader(source))


def first_level(menus: list[dict]) -> dict[str, int]:
    """The lowest starbase level whose menu offers a type (the menus name a faction by number, a type is one faction's)."""
    levels: dict[str, int] = {}
    for row in menus:
        found = STATION.search(row["station"])
        if not found:
            continue
        key = row["type"].lower()
        level = int(found.group(1))
        levels[key] = min(level, levels.get(key, level))
    return levels


def main() -> int:
    probe, output = sys.argv[1:]
    folder = Path(output)
    folder.mkdir(parents=True, exist_ok=True)
    result = subprocess.run(
        [probe, "env", "data/art/maps/_mp_space_coruscant.ted", "Normal_Default",
         str(TICKS), "1", str(folder), "duel:Empire:Rebel"],
        capture_output=True, text=True, check=False,
    )
    (folder / "stdout.txt").write_text(result.stdout, encoding="utf-8")
    (folder / "stderr.txt").write_text(result.stderr, encoding="utf-8")
    if result.returncode:
        print(result.stdout)
        print(result.stderr, file=sys.stderr)
        return result.returncode
    if "SKIPPED:" in result.stdout:
        print(result.stdout)
        return 0
    minutes = read(folder / "minutes.csv")
    purchases = read(folder / "purchases.csv")
    menus = read(folder / "menus.csv")
    levels = first_level(menus)
    factions = {1: "Empire", 2: "Rebel"}
    assert any(level == 2 for level in levels.values()), "the stock menus must offer units at a level-2 starbase"
    summary = {}
    for player, faction in factions.items():
        rows = [row for row in minutes if int(row["player"]) == player]
        assert rows, f"player {player} was not sampled"
        end = max(rows, key=lambda row: int(row["tick"]))
        reached_tech = max(int(row["tech_level"]) for row in rows)
        reached_station = max(int(row["station_level"]) for row in rows)
        bought = [row for row in purchases if int(row["player"]) == player and row["class"] in UNIT_CLASSES]
        by_level: dict[int, int] = {}
        for row in bought:
            level = levels.get(row["type"].lower())
            if level is not None:
                by_level[level] = by_level.get(level, 0) + 1
        summary[faction] = {"tech": reached_tech, "station": reached_station, "units_by_station_level": by_level,
                            "last_tick": int(end["tick"])}
        assert reached_tech >= 2, f"{faction} AI never reached tech 2 in {TICKS} ticks"
        assert reached_station >= 2, f"{faction} AI never upgraded its starbase to level 2"
        assert by_level.get(2, 0) >= 1, f"{faction} AI bought no unit from its level-2 starbase: {by_level}"
    (folder / "tier2.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
