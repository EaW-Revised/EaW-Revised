"""Bring the two lists that follow the baseline up to date: plan/lua-gap-plan.json and plan/inventories/lua-engine-surface.json.

    python -m tools.lua_api_scan ... --update-baseline --out-dir <dir>
    python -m tools.lua_api_scan.gap_plan --matrix <dir>/matrix.json

Gap plan: a name that left the baseline leaves its row, and an empty row goes. A new name joins the row of its family, whose
figures stay; a family without a row gets one with the figures of the matrix, over the profiles whose layers are all installed
(the others were scanned as the stock game). The rows are then ordered and numbered again.
Engine surface: a name the baseline lists as called leaves the never-called lists. The two notes are written by hand.
"""
from __future__ import annotations

import argparse
import json
import re
from pathlib import Path

from .surface import REPO, SURFACE

PLAN = REPO / "plan/lua-gap-plan.json"
BASELINE = Path(__file__).with_name("baseline.json")
CONFIG = Path(__file__).with_name("scan_config.json")
SEVERITY = {"critical": 0, "high": 1}


def family_of(name: str) -> str:
    """The part before the first dot or underscore; a leading underscore belongs to it."""
    return re.match(r"_*[^._]*", name)[0].lower()


def figures_of(matrix: dict) -> dict[tuple[str, str, str], dict]:
    """(host, kind, name) -> call sites, mods blocked and severity over the completely installed profiles."""
    complete = {p["id"] for p in matrix["profiles"] if p.get("complete")}
    out = {}
    for row in matrix["rows"]:
        cells = {name: cell for name, cell in row["per_profile"].items() if name in complete}
        if cells:
            out[row["host"], row["kind"], row["name"]] = {
                "sites": sum(c["call_sites"] for c in cells.values()), "mods": len(cells.keys() - {"stock"}),
                "severity": min((c["severity"] for c in cells.values()), key=lambda s: SEVERITY.get(s, len(SEVERITY)))}
    return out


def updated_plan(plan: dict, unbound: list[str], matrix: dict, lanes: dict[str, str]) -> dict:
    wanted = {tuple(key.split("|", 3)[1:]) for key in unbound}
    figures = figures_of(matrix)
    rows = [{**row, "names": [n for n in row["names"] if (row["host"], row["kind"], n) in wanted]} for row in plan["rows"]]
    rows = [row for row in rows if row["names"]]
    by_id = {row["id"]: row for row in rows}
    added: dict[str, list[tuple[str, str, str]]] = {}
    for host, kind, name in sorted(wanted - {(r["host"], r["kind"], n) for r in rows for n in r["names"]}):
        ident = f"{host}.{kind}.{family_of(name)}"
        if ident in by_id:
            by_id[ident]["names"] = sorted([*by_id[ident]["names"], name])
        else:
            added.setdefault(ident, []).append((host, kind, name))
    for ident, names in added.items():
        absent = [name for name in names if name not in figures]
        if absent:
            raise SystemExit(f"the matrix has no figures for {absent}: scan the profiles whose baseline rows name them")
        cells = [figures[name] for name in names]
        host, kind, first = names[0]
        rows.append({
            "id": ident, "host": host, "kind": kind, "family": family_of(first), "names": [name for _h, _k, name in names],
            "owner_lane": lanes[host], "mods_blocked": max(c["mods"] for c in cells), "order": len(plan["rows"]) + 1,
            "severity": min((c["severity"] for c in cells), key=SEVERITY.__getitem__),
            "call_sites": sum(c["sites"] for c in cells),
            "score": sum(c["sites"] * c["mods"] for c in cells)})
    lane_order = list(dict.fromkeys(row["owner_lane"] for row in rows))
    rows.sort(key=lambda r: (lane_order.index(r["owner_lane"]), SEVERITY[r["severity"]], -r["score"], r["order"], r["id"]))
    for lane in lane_order:
        for number, row in enumerate((r for r in rows if r["owner_lane"] == lane), 1):
            row["order"] = number
    return {**plan, "rows": rows}


def updated_surface(surface: dict, unbound: list[str]) -> dict:
    called = {tuple(key.split("|", 3)[2:]) for key in unbound}
    called |= {(kind, name.split(".", 1)[0]) for kind, name in called if kind == "global"}
    return {**surface, **{key: [row for row in surface[key] if (kind, row["name"]) not in called]
                          for key, kind in (("never_called_globals", "global"), ("never_called_members", "member"))}}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="lua_api_scan.gap_plan", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--matrix", type=Path, required=True, help="matrix.json of the scan that updated the baseline")
    parser.add_argument("--baseline", type=Path, default=BASELINE)
    parser.add_argument("--plan", type=Path, default=PLAN)
    parser.add_argument("--surface", type=Path, default=SURFACE)
    args = parser.parse_args(argv)

    def read(path: Path) -> dict:
        return json.loads(path.read_text(encoding="utf-8"))

    unbound = read(args.baseline)["unbound"]
    lanes = {host["id"]: host["lane"] for host in read(CONFIG)["hosts"]}
    for path, new in ((args.plan, updated_plan(read(args.plan), unbound, read(args.matrix), lanes)),
                      (args.surface, updated_surface(read(args.surface), unbound))):
        text = json.dumps(new, indent=1, ensure_ascii=False) + "\n"
        changed = text != path.read_text(encoding="utf-8")
        if changed:
            path.write_text(text, encoding="utf-8", newline="\n")
        print(f"{path.name}: {'rewritten' if changed else 'up to date'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
