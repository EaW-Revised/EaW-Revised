#!/usr/bin/env python3
"""Render the command reference tables of docs/console-guide.md from docs/registries/console-verbs.json.

The guide keeps its hand-written prose; only the text between `<!-- BEGIN GENERATED: <scope> -->` and
`<!-- END GENERATED: <scope> -->` is replaced. `--check` fails when the guide differs from the registry
or when a registry command has no marked table to land in.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
REGISTRY = "docs/registries/console-verbs.json"
GUIDE = "docs/console-guide.md"
SCOPES = ("core", "galactic", "battle")
ROW = re.compile(r"(<!-- BEGIN GENERATED: (\w+) -->\n)(.*?)(<!-- END GENERATED: \2 -->)", re.S)


def cell(text: str) -> str:
    return text.replace("|", chr(92) + "|").replace("\n", " ")


def usage(command: dict) -> str:
    parts = [command["name"]]
    for arg in command["args"]:
        parts.append(f"[{arg['name']}]" if arg["optional"] else f"<{arg['name']}>")
    return "`" + " ".join(parts) + "`"


def arguments(command: dict) -> str:
    if not command["args"]:
        return "none"
    rows = []
    for arg in command["args"]:
        default = f" Default: `{arg['default']}`." if arg["default"] else ""
        rows.append(f"`{arg['name']}`: {arg['text']}{default}")
    return "<br>".join(rows)


def render(registry: dict, scope: str) -> str:
    commands = [c for c in registry["commands"] if c["scope"] == scope]
    lines = ["| Command | Aliases | Arguments | What it does | Example | Replays and saves | Limits |",
             "|---|---|---|---|---|---|---|"]
    for c in commands:
        aliases = ", ".join(f"`{a}`" for a in c["aliases"]) or "none"
        lines.append("| " + " | ".join(cell(v) for v in (
            usage(c), aliases, arguments(c), c["summary"], f"`{c['example']}`", c["record"], c["limits"] or "none")) + " |")
    return "\n".join(lines) + "\n"


def validate(registry: dict) -> list[str]:
    errors = []
    ids = {v["id"]: v for v in registry["verbs"]}
    seen = set()
    for c in registry.get("commands", []):
        if c["scope"] not in SCOPES:
            errors.append(f"{c['name']}: unknown scope {c['scope']}")
        key = (c["scope"], c["name"])
        if key in seen:
            errors.append(f"duplicate command {key}")
        seen.add(key)
        for field in ("summary", "example", "record"):
            if not c.get(field):
                errors.append(f"{c['name']}: empty {field}")
        verb = c.get("verb")
        if verb is not None:
            row = ids.get(verb)
            if row is None or row["block"] != c["scope"]:
                errors.append(f"{c['name']}: verb {verb} is not a registry verb of the {c['scope']} block")
    used = {c.get("verb") for c in registry["commands"]}
    for verb in registry["verbs"]:
        if verb["id"] not in used and verb.get("console", True):
            errors.append(f"verb {verb['id']} {verb['name']} has no console command (set \"console\": false if it has none)")
    return errors


def apply(registry: dict, guide: str) -> str:
    found = set()

    def sub(match: re.Match) -> str:
        found.add(match.group(2))
        if match.group(2) not in SCOPES:
            raise SystemExit(f"unknown generated section {match.group(2)}")
        return match.group(1) + "\n" + render(registry, match.group(2)) + "\n" + match.group(4)

    result = ROW.sub(sub, guide)
    missing = set(SCOPES) - found
    if missing:
        raise SystemExit("guide has no generated section for: " + ", ".join(sorted(missing)))
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--check", action="store_true", help="fail when the guide is out of date")
    args = parser.parse_args()
    registry = json.loads((args.root / REGISTRY).read_text(encoding="utf-8"))
    errors = validate(registry)
    if errors:
        print("console guide: registry errors:\n  " + "\n  ".join(errors))
        return 1
    path = args.root / GUIDE
    current = path.read_text(encoding="utf-8")
    wanted = apply(registry, current)
    if args.check:
        if wanted != current:
            print(f"console guide: {GUIDE} is out of date; run python tools/docs/console_guide.py")
            return 1
        print("console guide: up to date")
        return 0
    if wanted != current:
        path.write_text(wanted, encoding="utf-8", newline="\n")
        print(f"console guide: wrote {GUIDE}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
