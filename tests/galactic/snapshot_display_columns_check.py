"""Every member of GalacticSnapshot is compared by display_change_since or named as never shown (#10260).

A presenter of a paused galaxy keeps what it drew when display_change_since returns nothing, so a member the compare
misses would stay on screen unchanged without any other test noticing.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

# Member -> what display_change_since compares it through.
COMPARED = {
    **{f"{name}_": f"{name}()" for name in (
        "history view_player ability_results ability_services corruption_transitions clock sale_types "
        "commissioned_originals actor_records players planets routes fleets events maximum_movement_distance "
        "fleet_control movement seat_control seats player_economy production control control_effects population "
        "observer observations income victory economy_forecast unfiltered_economy_forecast hero_action_menus "
        "economy_corruption black_market_menus corruption_menu planet_access native_planet_revisions").split()},
    "networked_transport_": "multiplayer()",
    "production_offers_": "offer_rows_identity()",
    "offer_book_": "offer_rows_identity()",
    "live_hero_action_menus_": "hero_action_menus()",
    "live_corruption_menu_": "corruption_menu()",
    "corruption_information_": "corruption_information_",
}
NEVER_SHOWN = {
    "completed_tick_": "the publication counter",
    "observer_input_generation_": "a cache identity of the AI",
    "economy_input_generation_": "a cache identity of the AI",
    "income_basis_cell_": "a derived cache",
    "native_base_": "the borrowed columns, read through the accessors",
    "native_changes_": "the written columns, read through the accessors",
    "native_columns_": "the written columns, read through the accessors",
    "event_frames_": "planet battle and owner-change times, read only by the script and AI context (#12269)",
}
# This publication's own events show or not by themselves; the ones the earlier publication carried were presented with it.
ONE_SIDED = {"events_"}
MEMBER = re.compile(r"[\s>*&]([a-z]\w*_)\s*(?:\{[^{}]*\})?;")


def members(header: str) -> set[str]:
    """The data members of the class: declarations at class depth whose name ends in an underscore."""
    body = header[header.index("class GalacticSnapshot final {"):]
    body = re.sub(r"//[^\n]*", "", body)
    found: set[str] = set()
    depth = 0
    for line in body.splitlines():
        if depth == 1 and not line.lstrip().startswith(("return", "using")):
            found.update(MEMBER.findall(line))
        depth += line.count("{") - line.count("}")
        if depth == 0 and "}" in line:
            break
    return found


def problems(header: str, source: str) -> list[str]:
    start = source.index("GalacticSnapshot::display_change_since(")
    compare = re.sub(r"//[^\n]*", "", source[start:source.index("\n}", start)])
    declared = members(header)
    listed = set(COMPARED) | set(NEVER_SHOWN)
    found = [f"{name}: a member display_change_since does not know; compare it there and list it here"
             for name in sorted(declared - listed)]
    found += [f"{name}: listed here but no longer a member" for name in sorted(listed - declared)]
    for name, through in sorted(COMPARED.items()):
        token = re.escape(through)
        mine = re.search(rf"(?<!shown\.)(?<!\w){token}", compare)
        theirs = re.search(rf"shown\.(?:native_root\(\)->)?{token}", compare)
        if not mine or not (theirs or name in ONE_SIDED):
            found.append(f"{name}: display_change_since no longer compares {through} of both publications")
    return found


def main(arguments: list[str]) -> int:
    root = Path(arguments[0]) if arguments else Path(__file__).resolve().parents[2]
    header = (root / "include/eawr/sim/galactic/snapshot.hpp").read_text(encoding="utf-8")
    source = (root / "src/sim/galactic/snapshot.cpp").read_text(encoding="utf-8")
    found = problems(header, source)
    # The check itself must notice a member nobody compares.
    probe = header.replace("IncomeBasisCell income_basis_cell_{};",
                           "IncomeBasisCell income_basis_cell_{};\n    std::vector<int> probe_column_;")
    if not any(line.startswith("probe_column_:") for line in problems(probe, source)):
        found.append("the check no longer finds an added member")
    for line in found:
        print(f"FAIL: {line}", file=sys.stderr)
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
