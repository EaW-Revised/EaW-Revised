#!/usr/bin/env python3
"""Generate the public XML tag report using only statuses.json.

Per PR: --pr [--base REF] (report/ may be stale). Batch job: --batch regenerates, --check verifies.
"""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
import html
import json
from pathlib import Path
import subprocess
import tempfile

if __package__ in (None, ""):
    from tag_registry import load_registry
else:
    from .tag_registry import load_registry

ROOT = Path(__file__).resolve().parents[2]
STATUSES = {
    "applied": "The value reaches our simulation or presentation; parsing alone does not count.",
    "partial": "Applied for the listed kinds, with missing kinds still to implement.",
    "todo": "A behaviour remains to implement; the ticket tracks the work.",
    "presentation-later": "Presentation work planned for later.",
    "foc-ignores": "The registry records evidence that FoC ignores this value.",
    "deferred": "Explicitly postponed; see the note or tracking ticket.",
    "by-design": "Our implementation intentionally replaces this mechanism; the evidence cites the rule that says so.",
    "land-or-galactic": "Land battle or galactic campaign work planned for later.",
    "multiplayer": "Multiplayer work planned for later.",
}
DONE = ("applied", "partial")
NOT_NEEDED = ("foc-ignores", "by-design")
LATER = ("presentation-later", "deferred", "land-or-galactic", "multiplayer")


def cell(value: object) -> str:
    """Literal table text: registry notes must not create links or break Markdown."""
    text = html.escape(str(value), quote=False).replace("#", "&#35;")
    return (text.replace("|", "&#124;").replace("`", "&#96;")
            .replace("[", "&#91;").replace("]", "&#93;")
            .replace("\r\n", "<br>").replace("\n", "<br>").replace("\r", "<br>"))


def ordered(values) -> list:
    return sorted(set(values), key=lambda value: (value.casefold(), value))


def counts(rows: list[dict]) -> Counter:
    result = Counter()
    for row in rows:
        result[row["status"]] += len(set(row["classes"]))
    return result


def tag_name(tag: str) -> str:
    """The name a modder types: the last part of the tag path, letter case ignored."""
    return tag.rsplit("/", 1)[-1].casefold()


def unreviewed(row: dict) -> bool:
    """Filled in automatically from the XML files; nobody has checked this row yet."""
    return row.get("basis") == "auto"


def open_names(rows: list[dict]) -> tuple[set, set]:
    """Tag names with open work: (checked and missing somewhere, only not checked yet)."""
    missing, waiting = set(), set()
    for row in rows:
        if row["status"] == "todo":
            (waiting if unreviewed(row) else missing).add(tag_name(row["tag"]))
    return missing, waiting - missing


def totals(rows: list[dict]) -> list[str]:
    status = counts(rows)
    waiting = sum(counts([row for row in rows if row["status"] == "todo" and unreviewed(row)]).values())
    lines = ["| Status | Pairs |", "|---|---:|"]
    matched = counts([row for row in rows if row["status"] == "applied" and row.get("basis") == "consumer-auto"])
    for name in STATUSES:
        lines.append(f"| {name} | {status[name]} |")
        if name == "applied" and matched:
            lines.append(f"| &nbsp;&nbsp;applied: consumer found for the same tag elsewhere, not reviewed | "
                         f"{sum(matched.values())} |")
        if name == "todo":
            lines += [f"| &nbsp;&nbsp;todo: checked and missing | {status['todo'] - waiting} |",
                      f"| &nbsp;&nbsp;todo: not checked yet | {waiting} |"]
    return lines + [f"| **Total** | **{sum(status.values())}** |"]


def headline(rows: list[dict]) -> list[str]:
    """The owner-facing summary: tag names first, pairs second, open work split by whether anyone checked it."""
    names = {tag_name(row["tag"]) for row in rows}
    missing, waiting = open_names(rows)
    used = {tag_name(row["tag"]) for row in rows if row["status"] in DONE}
    status = counts(rows)
    pairs = sum(status.values())
    todo_waiting = sum(counts([row for row in rows if row["status"] == "todo" and unreviewed(row)]).values())
    moved = [row for row in rows if row["status"] == "applied" and row.get("basis") == "consumer-auto"]
    matched, matched_names = counts(moved), {tag_name(row["tag"]) for row in moved}
    return ["## Where we stand", "",
            f"The game's XML files use **{len(names):,} different tag names**. A tag name such as `Max_Speed` "
            "appears on many kinds of object (ships, heroes, abilities, buildings), so the registry tracks "
            f"each combination separately: **{pairs:,} tag-on-object pairs**. The table gives both.", "",
            "| | Tag names | Pairs |", "|---|---:|---:|",
            f"| In the XML files | {len(names):,} | {pairs:,} |",
            f"| Used by our game somewhere (fully or partly) | {len(used):,} | "
            f"{status['applied'] + status['partial']:,} |",
            f"| Open, and checked: really missing | {len(missing):,} | {status['todo'] - todo_waiting:,} |",
            f"| Open, but nobody has checked yet | {len(waiting):,} | {todo_waiting:,} |",
            *([f"| Of the used pairs: consumer found for the same tag elsewhere, not reviewed | "
               f"{len(matched_names):,} | {sum(matched.values()):,} |"] if matched else []),
            "", "Most open pairs have not been checked by anyone yet: the registry filled them in automatically "
            "from the XML files, so \"open\" mostly means \"not checked\", not \"not working\". A tag name counts "
            "as used when at least one of its pairs is used, and as open when at least one is open, so one name "
            "can be in several rows and the name column does not add up. The name is the last part of the tag "
            "path with letter case ignored (`Abilities/Absorb_Blaster_Ability/Absorb_Chance` is `Absorb_Chance`).",
            ""]


def usage_summary(rows: list[dict]) -> list[str]:
    """Keep the reader's overview tied to the same pairs as the detailed pages."""
    status = counts(rows)
    lines = ["## What is used and what is not", "",
             f"The registry covers {sum(status.values()):,} class/tag pairs. "
             f"It records {status['applied']:,} as applied and {status['partial']:,} as partly applied; "
             f"{status['todo']:,} are open. Parsing a value alone does not count as using it.", "",
             f"Not needed: {', '.join(f'{status[name]:,} {name}' for name in NOT_NEEDED)}. "
             f"Planned for later: {', '.join(f'{status[name]:,} {name}' for name in LATER)}. "
             "Later labels describe postponed work, not proof that the game ignores those values.", "",
             "By area:", ""]
    for area in ordered(row['area'] for row in rows):
        selected = counts([row for row in rows if row['area'] == area])
        lines.append(f"- **{cell(area)}**: {sum(selected.values()):,} pairs; "
                     f"{selected['applied']:,} applied, {selected['partial']:,} partial, "
                     f"{selected['todo']:,} open, "
                     f"{sum(n for s, n in selected.items() if s not in {'applied', 'partial', 'todo'}):,} "
                     "not needed or planned for later.")
    groups = defaultdict(list)
    for row in rows:
        if row['status'] in ('todo', 'partial'):
            groups[(row['area'], row['status'], row.get('ticket'))].append(row)
    largest = sorted(groups.items(), key=lambda item: (-sum(counts(item[1]).values()), str(item[0])))[:8]
    lines += ["", "The largest outstanding groups are:", ""]
    for (area, state, ticket), selected in largest:
        examples = ordered(row['tag'] for row in selected)[:3]
        tracker = f" (legacy #{ticket})" if isinstance(ticket, int) else " (no tracker recorded)"
        lines.append(f"- **{cell(area)} / {state}**: {sum(counts(selected).values()):,} pairs, "
                     f"including {', '.join(cell(tag) for tag in examples)}{tracker}.")
    lines += ["", "Each area's tables below name the missing kinds, current consumers and tracking ticket. "
              "An applied claim remains subject to consumer review; these totals are not runtime coverage.", ""]
    return lines


def render(registry: dict) -> dict[str, str]:
    rows = registry["rows"]
    areas = ordered(row["area"] for row in rows)
    if any(not area.replace("-", "").isalnum() for area in areas):
        raise ValueError("area must be a filename-safe name")
    intro = ["# XML tag coverage", "", "Generated from [statuses.json](../statuses.json). For how coverage is assessed, see the",
             "[registry guide](../../tag-coverage.md). These are registry claims, not a runtime test of every tag.", "",
             "Below the summary, counts are **(object class, tag) pairs**, not unique tag names or JSON rows.",
             "A row shared by three classes contributes three pairs. All scopes are counted together.", ""]
    intro += headline(rows)
    intro += usage_summary(rows)
    intro += ["## Status legend", "", "| Status | Meaning |", "|---|---|"]
    intro += [f"| {status} | {meaning} |" for status, meaning in STATUSES.items()]
    intro += ["", "## Totals by status", ""] + totals(rows)
    intro += ["", "## Totals by area", "", "| Area | Tag names | Pairs | Open pairs | Open, not checked yet |",
              "|---|---:|---:|---:|---:|"]
    result = {}
    for area in areas:
        selected = [row for row in rows if row["area"] == area]
        status = counts(selected)
        waiting = sum(counts([row for row in selected if row["status"] == "todo" and unreviewed(row)]).values())
        intro.append(f"| [{cell(area)}]({area}.md) | {len({tag_name(row['tag']) for row in selected})} | "
                     f"{sum(status.values())} | {status['todo']} | {waiting} |")
        lines = [f"# {cell(area)} tag coverage", "", "[All areas and legend](README.md)", ""] + totals(selected)
        lines += ["", "Tables group the exact object class families listed together in the registry. Object kinds",
                  "are station, ship, squadron or craft when specified; an empty kind list means the whole",
                  "listed class. Each consumer retains its own kinds and rule IDs. Rule IDs are plain text:",
                  "the registry does not supply public link targets. Tickets refer to the private tracker",
                  "and are plain numbers. Code locations are repository paths without identifier anchors.", ""]
        families = defaultdict(list)
        for row in selected:
            families[tuple(ordered(row["classes"]))].append(row)
        for family in sorted(families, key=lambda names: tuple((name.casefold(), name) for name in names)):
            lines += ["## " + ", ".join(cell(name) for name in family), "",
                      "| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |",
                      "|---|---|---|---|---|---|---|"]
            for row in sorted(families[family], key=lambda row: (row["tag"].casefold(), row["tag"], json.dumps(row, sort_keys=True))):
                applications = sorted(row.get("applied", []), key=lambda item: json.dumps(item, sort_keys=True))
                kinds = []
                rules = []
                paths = []
                for application in applications:
                    path = application["code"].split("#", 1)[0]
                    kind = ", ".join(ordered(application.get("types", []))) or "whole class"
                    kinds.append(f"{kind} ({path})")
                    rules.append(", ".join(ordered(application.get("rules", []))) or "none recorded")
                    paths.append(path)
                if row.get("missing_types"):
                    kinds.append("missing: " + ", ".join(ordered(row["missing_types"])))
                notes = [row[key] for key in ("note", "evidence") if row.get(key)]
                for exclusion in sorted(row.get("no_targets", []), key=lambda item: json.dumps(item, sort_keys=True)):
                    kind = ", ".join(ordered(exclusion["types"]))
                    kinds.append(f"{kind}: {exclusion['status']}")
                    source = exclusion["evidence"]
                    notes.append(f"{kind}: {registry.get('evidence', {}).get(source, source)}")
                if row.get("basis"):
                    notes.append("basis: " + row["basis"])
                if row.get("trace"):
                    notes.append("trace: " + row["trace"])
                values = [row["tag"], row["status"], "; ".join(kinds) or "application not recorded",
                          "; ".join(rules) or "—", row.get("ticket", "—"), "; ".join(ordered(paths)) or "—", "; ".join(notes) or "—"]
                lines.append("| " + " | ".join(cell(value) for value in values) + " |")
            lines.append("")
        result[f"{area}.md"] = "\n".join(lines).rstrip() + "\n"
    intro += ["", "Regenerate with `python tools/inventory/tag_report.py --batch`, then verify with "
              "`python tools/inventory/tag_report.py --check`. Do not edit generated pages by hand.", ""]
    result["README.md"] = "\n".join(intro)
    return result


def write_report(pages: dict[str, str], destination: Path) -> None:
    destination.mkdir(parents=True, exist_ok=True)
    for stale in destination.glob("*.md"):
        if stale.name not in pages:
            stale.unlink()
    for name, content in pages.items():
        (destination / name).write_bytes(content.encode("utf-8"))


def check_report(pages: dict[str, str], destination: Path) -> list[str]:
    # Exercise the same writer as regeneration, including byte-for-byte LF output.
    with tempfile.TemporaryDirectory(prefix="tag-report-") as temporary:
        generated = Path(temporary)
        write_report(pages, generated)
        actual = {path.name for path in destination.glob("*.md")}
        return sorted(name for name in actual | set(pages)
                      if name not in pages or name not in actual
                      or (destination / name).read_bytes() != (generated / name).read_bytes())


def touched_pages(base: str, destination: Path) -> list[str]:
    """Report pages (by name) that differ from `base`, including deletions, per git."""
    try:
        relative = destination.resolve().relative_to(ROOT.resolve()).as_posix()
    except ValueError as error:
        raise ValueError("--pr --base requires --out inside the repository") from error
    result = subprocess.run(["git", "diff", "--name-only", "-z", f"{base}...HEAD", "--", relative],
                            cwd=ROOT, capture_output=True, text=True)
    if result.returncode:
        raise ValueError(f"cannot compare report pages with base {base!r}; "
                         "fetch the base ref and ensure it shares history with HEAD")
    return sorted(Path(line).name for line in result.stdout.split("\0") if line.endswith(".md"))


def pr_check(pages: dict[str, str], destination: Path, base: str | None) -> int:
    """Per-PR gate: statuses.json loaded (and so parsed); report/ may stay stale but is never hand-edited."""
    if base is None:
        print(f"XML tag report (per-PR): registry renders {len(pages)} pages; report/ freshness is a batch check.")
        return 0
    different = set(check_report(pages, destination))
    hand_edited = [name for name in touched_pages(base, destination) if name in different]
    if hand_edited:
        print("XML tag report pages were edited but do not match a regen: " + ", ".join(hand_edited))
        print("Leave docs/tag-coverage/report/ alone in PRs; the batch job runs "
              "python tools/inventory/tag_report.py --batch.")
        return 1
    print(f"XML tag report (per-PR): no hand-edited pages versus {base}.")
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--statuses", type=Path, default=ROOT / "docs/tag-coverage/statuses.json")
    parser.add_argument("--out", type=Path, default=ROOT / "docs/tag-coverage/report")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true",
                      help="batch/release gate: fail if report/ differs from a regen of statuses.json")
    mode.add_argument("--batch", action="store_true",
                      help="batch job: regenerate report/, list the pages that changed, verify the result")
    mode.add_argument("--pr", action="store_true",
                      help="per-PR gate: validate statuses.json; report/ may be stale")
    parser.add_argument("--base", help="with --pr: git base ref; fail if a PR touched report pages that do not match a regen")
    args = parser.parse_args(argv)
    pages = render(load_registry(args.statuses))
    if args.pr:
        try:
            return pr_check(pages, args.out, args.base)
        except ValueError as error:
            parser.error(str(error))
    if args.base:
        parser.error("--base only applies to --pr")
    if args.check:
        different = check_report(pages, args.out)
        if different:
            print("XML tag report is stale: " + ", ".join(different))
            print("Run python tools/inventory/tag_report.py --batch (batch job) and commit docs/tag-coverage/report/.")
            return 1
        print(f"XML tag report: {len(pages)} pages match.")
    elif args.batch:
        changed = check_report(pages, args.out)
        write_report(pages, args.out)
        if check_report(pages, args.out):
            print("XML tag report: regeneration did not converge.")
            return 1
        print(f"XML tag report: wrote {len(pages)} pages, {len(changed)} changed"
              + (": " + ", ".join(changed) if changed else "."))
    else:
        write_report(pages, args.out)
        print(f"XML tag report: wrote {len(pages)} pages.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
