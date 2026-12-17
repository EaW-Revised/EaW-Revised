"""Refresh the bound_in lists of plan/inventories/lua-engine-surface.json from the host binding tables.

    python -m tools.lua_api_scan.surface

Needs no mods and no build. The never-called names themselves come from the engine walk and are not changed.
"""
from __future__ import annotations

import json
from pathlib import Path

from . import bindings, scan

REPO = Path(__file__).resolve().parents[2]
SURFACE = REPO / "plan/inventories/lua-engine-surface.json"


def refreshed(surface: dict) -> dict:
    config = scan.load_config(REPO / "tools/lua_api_scan/scan_config.json")
    host_bind = bindings.read_all(REPO, config["hosts"], config.get("follow"))

    def bound(kind: str, name: str) -> list[str]:
        return sorted(host for host, b in host_bind.items()
                      if (b.knows_global(name) if kind == "global" else b.knows_member(name)) and name not in b.stubs)

    for key, kind in (("never_called_globals", "global"), ("never_called_members", "member")):
        for row in surface[key]:
            row["bound_in"] = bound(kind, row["name"])
    return surface


def main() -> int:
    text = SURFACE.read_text(encoding="utf-8")
    new = json.dumps(refreshed(json.loads(text)), indent=1) + "\n"
    if new == text:
        print("engine surface: up to date")
    else:
        SURFACE.write_text(new, encoding="utf-8", newline="\n")
        print("engine surface: rewritten")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
