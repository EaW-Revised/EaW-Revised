#!/usr/bin/env python3
"""Move unchecked `todo` rows to `applied` where another row already shows a consumer of the same tag path.

    python tools/inventory/tag_consumer_pass.py --dry-run     # counts and exclusions, writes nothing
    python tools/inventory/tag_consumer_pass.py               # apply to the registry shards
    python tools/inventory/tag_consumer_pass.py --sample 30 --seed 1201 --sample-out <file>

The strict rule (the one proposed with the tag report): a `todo` row with `basis: auto` becomes `applied` when the
SAME full tag path has an `applied` row (any class) whose consumer covers the whole class (a target with no `types`
restriction). The consumer (code location and rule IDs) is copied onto the moved row and the row gets
`basis: consumer-auto`, which the report counts apart from `reviewed` and `auto`. Nobody has read the code for the
moved row's class: the basis says so and a reviewer can find and revert every moved row by it.

Literal read (round 3): a consumer counts only when the cited function (the top-level block around the cited anchor)
names the tag as a string literal (`"Scale_Factor"`: the reader asks the data for that tag); a snake_case member, a
comment or a shared path is not a read. Readers that act only on a breakoff prop, a decoration placement or a
neutralization cost (CONDITIONAL_READERS) and the HUD unit cards for props or markers never move rows.

Kind reach (round 2): a consumer reaches an object kind only where it is cited. A row moves only when its class kind
(`class_kind`: space-prop, prop (and `structure`: one kind per class), space-unit, hero, structure, ground-unit, marker, projectile, particle, ...) is a kind
of a class that an applied non-moved row of the SAME tag cites this consumer for. A consumer with no known kind (its
citing rows are abstract or non-object classes) moves nothing. Abstract and non-object classes (Template, Dummy,
DummyStructure, GC_Dummy, Container, UnregognizedObject, menu/debug objects) never receive a copy.

Left alone, each listed in the dry-run output:
- land-object tags: a `Land_` tag name, or a row whose classes are ground or land classes;
- consumers that only parse: a target in the data layer (`src/data/`) stores values and no gameplay or presentation
  code reads them there; land-only consumers (a file with `land` in its name); targets with a `trace_scope`;
- tactical-class rows whose only consumer is galactic auto-resolve code (the registry gate refuses that).

A moved row keeps its tag, classes, area and ticket; the backlog note is replaced because it contradicts the status.
Moved rows are never used as consumers, so a second run finds nothing to do (idempotent).
"""
from __future__ import annotations

import argparse
import json
import random
import re
import sys
from collections import Counter, defaultdict
from pathlib import Path
from typing import Any, Iterable

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import tag_registry as tr
else:
    from . import tag_registry as tr

ROOT = Path(__file__).resolve().parents[2]
BASIS = "consumer-auto"
NOTE = ("consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not "
        "been read for this class.")
PARSE_ONLY_PREFIXES = ("src/data/",)
MAX_TARGETS = 3

# Consumers that read a tag only on a narrow path: a breakoff prop that a hardpoint names, a placement that is a
# decoration, or a neutralization that needs a cost. They do not reach every class of the tag, so they never move rows.
# (folded tag leaf, source file name) -> why.
CONDITIONAL_READERS = {
    ("death_explosions", "debris_props.cpp"): "read only for a breakoff prop that a hardpoint names",
    ("death_sfxevent_start_die", "battle_audio_prepare.cpp"): "read only for a breakoff prop",
    ("space_model_name", "space_populate_arrivals.cpp"): "reads the name only to word an undrawn-model log line",
    ("is_discardable", "start.cpp"): "read only when the placement is a decoration",
    ("can_be_neutralized_by_minor_heroes", "ability_neutralize.cpp"): "acts only when Neutralization_Cost > 0",
    ("can_be_neutralized_by_minor_heroes", "live_setup.cpp"): "acts only when Neutralization_Cost > 0",
}

# Consumers that serve only some kinds even where a same-tag row of another kind cites them: the HUD unit/ability
# cards are built for selectable units and structures, not for props, markers, projectiles or particles.
# File -> kind prefixes refused.
CONSUMER_REFUSED_KINDS = {
    "src/presentation/ui/hud_shell.cpp": ("space-prop", "prop", "marker", "projectile", "particle"),
}


def fold(text: str) -> str:
    return tr.ascii_fold(text)


def is_land_tag(tag: str) -> bool:
    return any(part.startswith("land_") for part in fold(tag).split("/"))


def is_land_class(name: str) -> bool:
    folded = fold(name)
    return "ground" in folded or folded.startswith("land") or "_land" in folded


# Classes that are not game objects in play: templates, dummies, containers and unrecognised objects get no copies.
ABSTRACT_CLASSES = frozenset({"template", "dummy", "dummystructure", "gc_dummy", "container", "unregognizedobject",
                              "menuobject", "debug_dummy", "debug_objects", "template_data", "template_groundbase",
                              "template_ground_structure", "flagshiptemplate", "groundwartemplate"})
# Ordered (pattern on the folded class name, kind). The first match wins; no match means unknown kind (no move).
KIND_RULES = tuple((re.compile(pattern), kind) for pattern, kind in (
    (r"^(cin_|yoden_cin)", None),
    (r"^(spaceprop|spaceprops_|yoden_spaceprop|props_space|spaceturret)", "space-prop"),
    (r"^(prop_|props_|yoden_prop|w_props|polemarchus_prop|miscobject|upgradeobject|mission_object)", "prop"),
    (r"^(markermode|marker|eventmarker|infomarker|militiamarker|scriptmarker|multiplayerstructuremarker)", "marker"),
    (r"^(projectile|cin_projectile)$", "projectile"),
    (r"^particle$", "particle"),
    (r"^(herocompany|heros?unit|hero_unit|genericherounit|spacehero|yoden_moving_hero|yoden_model_hero)$", "hero"),
    (r"^(yoden_moving_(vehicle|infantry)|yoden_model_(vehicle|infantry)|groundinfantry|groundvehicle|groundcompany|"
     r"assistancecompany|slavecompany|slave_unit|death_?clone)$", "ground-unit"),
    (r"^starbase$", "starbase"),
    (r"^(specialstructure|secondarystructure|spacebuildable|spacestructure)$", "space-structure"),
    (r"^(generic_structure|tactical_structure|tactical_capturable|indigenous_structure|techbuilding|spawnbuilding)$",
     "structure"),
    (r"^(skirmishsquadron|squadron)$", "squadron"),
    (r"^(space_indigenous_unit|spacefauna|indigenous_unit|indigenous_passive)$", "indigenous"),
    (r"^(spaceunit|space_unit|uniqueunit|transportunit|freighter|dcunit|skirmishspaceunit|"
     r"skirmishunit|survivalspaceunit|underconstructionship|special_unit|assistance_unit|mobile_defense_unit|"
     r"corvette|tie_(fighter|bomber)|captureableship|flagshipunit)$", "space-unit"),
))


def class_kind(name: str) -> str | None:
    """Object kind of a class, or None when the class is abstract, not an in-play object, or of unknown kind."""
    folded = fold(name)
    if folded in ABSTRACT_CLASSES:
        return None
    for pattern, kind in KIND_RULES:
        if pattern.match(folded):
            # Prop families differ a lot (defunct, story, wave, ported props are not placed or produced alike), so
            # each prop class is its own kind: a consumer reaches it only where it is cited for that same class.
            return f"{kind}:{folded}" if kind in ("prop", "structure") else kind
    return None


_SOURCE_CACHE: dict[str, list[str]] = {}


def source_lines(path: str) -> list[str]:
    """Lines of a repo file (cached); tests replace this to supply fake sources."""
    if path not in _SOURCE_CACHE:
        file = ROOT / path
        _SOURCE_CACHE[path] = file.read_text(encoding="utf-8", errors="replace").splitlines() if file.is_file() else []
    return _SOURCE_CACHE[path]


# A tag name passed as the label of a scaling helper (`scaled(value, id, "Max_Speed")`) only words a diagnostic note.
LABEL_CALL = re.compile(r"(?<![A-Za-z0-9_])(?:scaled|times)\(")


def tag_leaf(tag: str) -> str:
    """The name the reader code uses: the last path segment, or the segment before an `@attribute` leaf."""
    parts = [p for p in tag.split("/") if p]
    if parts and parts[-1].startswith("@") and len(parts) > 1:
        return parts[-2]
    return (parts[-1] if parts else tag).lstrip("@")


def literal_pattern(tag: str) -> re.Pattern[str]:
    """The tag leaf as a whole string literal, case-insensitive: `"Scale_Factor"`, `"Abilities/X/Scale_Factor"`.

    A snake_case member (`unit.scale_factor`) or a comment is not a literal read of the tag: the reader code has to
    name the tag it asks the data for."""
    return re.compile(r'"(?:[^"\\]*/)?' + re.escape(tag_leaf(tag)) + r'"', re.IGNORECASE)


def anchor_window(lines: list[str], anchor: str) -> tuple[int, int] | None:
    """Line range (0-based, end exclusive) of the top-level block around the first line naming the anchor's last
    identifier: from the line after the previous column-0 `}` to the next column-0 `}`. None when the anchor is
    missing from the file (a stale citation)."""
    ident = re.split(r"::|[.#>-]+", anchor)[-1] if anchor else ""
    if not ident:
        return 0, len(lines)
    word = re.compile(rf"(?<![A-Za-z0-9_]){re.escape(ident)}(?![A-Za-z0-9_])")
    first = next((i for i, line in enumerate(lines) if word.search(line)), None)
    if first is None:
        return None
    start = next((i + 1 for i in range(first, -1, -1) if lines[i].startswith("}")), 0)
    end = next((i + 1 for i in range(first + 1, len(lines)) if lines[i].startswith("}")), len(lines))
    return start, end


def literal_read_line(tag: str, code: str) -> int | None:
    """Line number of the first non-comment line, in the block of the cited anchor, that names the tag as a string
    literal; None when the cited code never reads the tag."""
    path, anchor = tr.code_location(code)
    lines = source_lines(path)
    window = anchor_window(lines, anchor)
    if window is None:
        return None
    pattern = literal_pattern(tag)
    for number in range(window[0], window[1]):
        line = lines[number]
        code_part = line.split("//")[0]
        if not line.lstrip().startswith(("*", "/*", "#")) and pattern.search(code_part) and not LABEL_CALL.search(code_part):
            return number + 1
    return None


# Files whose string literals of tag names are only diagnostic labels for values the data layer already parsed
# (`clamp(value, 0, limit, "Custom_Hard_XExtent")`), so a literal there is not a read.
LABEL_ONLY_FILES = ("src/units/unit_motion.cpp",)
# Galactic neutralization cost curves apply only when a Neutralization_Cost is set (cost-conditional).
CONDITIONAL_LEAF_PREFIXES = {"live_setup.cpp": ("cost_mod_by_", "general_major_hero_cost_mod", "general_minor_hero_cost_mod")}


def conditional_reason(tag: str, code: str) -> str | None:
    path = tr.code_location(code)[0] or ""
    if path in LABEL_ONLY_FILES:
        return "the tag name is only a diagnostic label in this file"
    if fold(tag_leaf(tag)).startswith(CONDITIONAL_LEAF_PREFIXES.get(path.rsplit("/", 1)[-1], ())):
        return "read only when a neutralization cost is set"
    return CONDITIONAL_READERS.get((fold(tag_leaf(tag)), path.rsplit("/", 1)[-1]))


def consumer_exclusion(target: dict[str, Any]) -> str | None:
    """Why this target is not a whole-class consumer, or None when it is one."""
    path = tr.code_location(str(target.get("code", "")))[0] or ""
    if target.get("types"):
        return "kind-restricted"
    if "trace_scope" in target:
        return "trace-scoped"
    if path.startswith(PARSE_ONLY_PREFIXES):
        return "parse-only"
    if "land" in path.rsplit("/", 1)[-1]:
        return "land-only"
    return None


def consumer_map(rows: Iterable[dict[str, Any]]) -> dict[str, list[dict[str, Any]]]:
    """Folded tag path -> usable consumer targets from `applied` rows that are not themselves moved rows."""
    found: dict[str, dict[str, dict[str, Any]]] = defaultdict(dict)
    for row in rows:
        if row["status"] != "applied" or row.get("basis") == BASIS:
            continue
        reviewed = row.get("basis", "reviewed") == "reviewed"
        for target in row.get("applied", []):
            if consumer_exclusion(target):
                continue
            if conditional_reason(row["tag"], target["code"]) or literal_read_line(row["tag"], target["code"]) is None:
                continue
            entry = {"code": target["code"], "rules": sorted(target.get("rules", [])), "types": []}
            kinds = {k for k in (class_kind(c) for c in row["classes"]) if k}
            known = found[fold(row["tag"])].get(entry["code"])
            if known is None:
                found[fold(row["tag"])][entry["code"]] = dict(entry, _reviewed=reviewed, _kinds=set(kinds))
                continue
            known["_kinds"] |= kinds
            if reviewed and not known["_reviewed"]:
                known.update(entry, _reviewed=True)
    result: dict[str, list[dict[str, Any]]] = {}
    for tag, targets in found.items():
        ranked = sorted(targets.values(), key=lambda t: (not t["_reviewed"], t["code"]))
        result[tag] = [dict(t) for t in ranked]
    return result


def plan(rows: list[dict[str, Any]]) -> tuple[list[tuple[dict[str, Any], list[dict[str, Any]]]], dict[str, list[dict[str, Any]]]]:
    """([(todo row, targets to copy)], {reason: [excluded todo rows]})."""
    consumers = consumer_map(rows)
    every_applied = {fold(r["tag"]) for r in rows if r["status"] == "applied" and r.get("basis") != BASIS}
    moves, excluded = [], defaultdict(list)
    for row in rows:
        if row["status"] != "todo" or row.get("basis") != "auto":
            continue
        key = fold(row["tag"])
        if key not in every_applied:
            continue
        if is_land_tag(row["tag"]):
            excluded["land-tag"].append(row)
        elif any(is_land_class(c) for c in row["classes"]):
            excluded["land-class"].append(row)
        elif key not in consumers:
            excluded["no-whole-class-consumer"].append(row)
        else:
            kinds = {class_kind(c) for c in row["classes"]}
            kind = next(iter(kinds)) if len(kinds) == 1 else None
            if any(fold(c) in ABSTRACT_CLASSES for c in row["classes"]):
                excluded["abstract-class"].append(row)
                continue
            if kind is None:
                excluded["unknown-kind"].append(row)
                continue
            targets = [t for t in consumers[key] if kind in t["_kinds"]
                       and not kind.startswith(CONSUMER_REFUSED_KINDS.get(tr.code_location(t["code"])[0], ()))][:MAX_TARGETS]
            if not targets:
                excluded["consumer-does-not-reach-kind"].append(row)
                continue
            targets = [{k: v for k, v in t.items() if not k.startswith("_")} for t in targets]
            tactical = any(fold(c) in tr.TACTICAL_CLASSES for c in row["classes"])
            if tactical and all(tr.AUTO_RESOLVE_CODE.match(tr.code_location(t["code"])[0] or "") for t in targets):
                excluded["auto-resolve-only-for-tactical-class"].append(row)
            else:
                moves.append((row, targets))
    return moves, excluded


def apply_moves(moves: list[tuple[dict[str, Any], list[dict[str, Any]]]]) -> None:
    for row, targets in moves:
        row.update(status="applied", basis=BASIS, applied=[dict(t) for t in targets], note=NOTE)


def moved_rows(rows: Iterable[dict[str, Any]]) -> list[dict[str, Any]]:
    return sorted((r for r in rows if r.get("basis") == BASIS and r["status"] == "applied"),
                  key=lambda r: (fold(r["tag"]), fold(r["classes"][0])))


def sample_rows(rows: Iterable[dict[str, Any]], count: int, seed: int) -> list[dict[str, Any]]:
    pool = moved_rows(rows)
    return random.Random(seed).sample(pool, min(count, len(pool)))


# The reviewer's 60 rows of round 2 (author sample seed 1202 + reviewer sample seed 5501): C correct, W wrong, U unclear.
REVIEWED_ROWS = (
    ("Scale_Factor", "SpaceProp_Ship", "U"), ("Scale_Factor", "SpaceProp_LowOrbit", "U"), ("Scale_Factor", "SpaceTurret", "U"),
    ("Text_ID", "SpaceHero", "C"), ("Specific_Death_Anim_Index", "Assistance_Unit", "U"), ("Is_Nebula", "SpaceProp_Obstacle", "C"),
    ("Armor_Type", "Special_Unit", "C"), ("Tactical_Health", "Hero_Unit", "U"),
    ("Ranged_Target_Z_Adjust", "SpaceBuildable", "C"), ("SFXEvent_Tactical_Build_Complete", "Special_Unit", "C"),
    ("Abilities/Neutralize_Hero_Ability/Target_Respawn_Time_In_Secs", "HeroCompany", "W"),
    ("Unit_Abilities_Data/Unit_Ability/Recharge_Seconds", "SpaceHero", "C"), ("GUI_Bounds_Scale", "GenericHeroUnit", "C"),
    ("Tactical_Production_Queue", "SkirmishSquadron", "U"), ("Target_Bones", "DCUnit", "C"),
    ("Turret_Elevate_Extent_Degrees", "Special_Unit", "U"), ("Icon_Name", "Special_Unit", "C"),
    ("Unit_Abilities_Data/Unit_Ability/Recharge_Seconds", "SecondaryStructure", "C"), ("Text_ID", "SpaceProp_Ship", "U"),
    ("Encyclopedia_Good_Against", "TransportUnit", "C"), ("Death_Explosions", "Yoden_SpaceProp", "U"),
    ("SFXEvent_Move", "Assistance_Unit", "C"), ("Loop_Idle_Anim_00", "Yoden_Moving_Vehicle", "C"),
    ("Target_Bones", "TransportUnit", "C"), ("Space_Layer", "Props_Space", "U"), ("Damage_Type", "TransportUnit", "U"),
    ("Death_Clone", "HeroCompany", "C"), ("Abilities/Neutralize_Hero_Ability/@Name", "HeroCompany", "U"),
    ("Death_SFXEvent_Start_Die", "Yoden_SpaceProp", "U"), ("Select_Box_Scale", "Space_Indigenous_Unit", "C"),
    ("Targeting_Max_Attack_Distance", "HeroCompany", "C"), ("AI_Combat_Power", "HeroCompany", "U"),
    ("Is_Visible_On_Enemy_Radar", "GenericHeroUnit", "C"), ("Is_Decoration", "SpaceProp_Planet", "C"),
    ("Encyclopedia_Vulnerable_To", "HeroUnit", "C"), ("Is_Discardable", "SpaceProp_Ship", "U"),
    ("HardPoints", "Space_Unit", "C"), ("Projectile_Fire_Pulse_Count", "Space_Unit", "C"),
    ("Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text", "SkirmishSpaceUnit", "U"),
    ("Remove_Upon_Death", "Assistance_Unit", "C"), ("Projectile_Types", "Space_Unit", "W"),
    ("Abilities/Neutralize_Hero_Ability/Owner_Respawn_Time_In_Secs", "HeroCompany", "W"),
    ("Influences_Capture_Point", "Hero_Unit", "U"), ("Space_Layer", "Special_Unit", "U"), ("Armor_Type", "UnderConstructionShip", "C"),
    ("Can_Be_Neutralized_By_Minor_Heroes", "Freighter", "U"), ("Layer_Z_Adjust", "SpaceProp_Planet", "C"),
    ("Unit_Abilities_Data/Unit_Ability/SFXEvent_GUI_Unit_Ability_Deactivated", "SkirmishSpaceUnit", "C"),
    ("Unit_Abilities_Data/Unit_Ability/SFXEvent_GUI_Unit_Ability_Activated", "Assistance_Unit", "C"),
    ("Death_Explosions", "SpaceProp_PlanetScape", "U"), ("Encyclopedia_Good_Against", "HeroUnit", "C"))
EXCLUSION_TEXT = {
    "no-whole-class-consumer": "no consumer cited for this tag names it as a string literal inside the cited function "
                               "(literal-read rule), or the only readers are breakoff/conditional ones",
    "consumer-does-not-reach-kind": "the consumers that do read it by name are cited for other object kinds only",
    "unknown-kind": "class kind unknown", "abstract-class": "abstract or non-object class",
    "land-class": "land class", "land-tag": "land tag",
}

def source_line(root: Path, code: str, tag: str | None = None) -> str:
    """`path:line` of the literal read of the tag when known, else of the anchor's last identifier."""
    if tag is not None and root == ROOT:
        line = literal_read_line(tag, code)
        if line:
            return f"{tr.code_location(code)[0]}:{line}"
    path, anchor = tr.code_location(code)
    ident = re.split(r"::|[.#>-]+", anchor or "")[-1] if anchor else ""
    file = root / (path or "")
    if path and ident and file.is_file():
        for number, line in enumerate(file.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            if ident in line:
                return f"{path}:{number}"
    return path or code


def citing_classes(rows: list[dict[str, Any]], tag: str, code: str) -> list[str]:
    return sorted({c for r in rows if r["status"] == "applied" and r.get("basis") != BASIS and fold(r["tag"]) == fold(tag)
                   and any(t["code"] == code for t in r.get("applied", [])) for c in r["classes"]}, key=fold)


def sample_text(rows: list[dict[str, Any]], count: int, seed: int, all_rows: list[dict[str, Any]] | None = None,
                root: Path = ROOT) -> str:
    all_rows = all_rows if all_rows is not None else rows
    lines = [f"# consumer-auto sample ({count} rows, seed {seed})", "",
             "Generated by `python tools/inventory/tag_consumer_pass.py --sample "
             f"{count} --seed {seed} --sample-out <this file>`: a seeded random draw from the rows with "
             "`basis: consumer-auto`, for a reviewer to spot-check. For each row: does the cited code read this tag "
             "for this class? Do not edit by hand. The reach column names the classes (and so the object kind) an "
             "already applied row of the same tag cites this consumer for; a row only moves when its class kind is "
             "one of those kinds.", "",
             "| Tag | Class (kind) | Consumer (file:line) | Rules | Reach: cited for |", "|---|---|---|---|---|"]
    for row in rows:
        for target in row["applied"]:
            cites = citing_classes(all_rows, row["tag"], target["code"])
            lines.append(f"| `{row['tag']}` | {', '.join(row['classes'])} ({class_kind(row['classes'][0])}) | "
                         f"`{source_line(root, target['code'], row['tag'])}` | {', '.join(target['rules']) or '-'} | "
                         f"{', '.join(cites[:4])}{' ...' if len(cites) > 4 else ''} |")
    _excluded_moves, excluded = plan(all_rows)
    why = {(fold(r["tag"]), r["classes"][0]): reason for reason, items in excluded.items() for r in items}
    lines += ["", "## The 60 rows of the round-2 review, re-verified in round 3", "",
              "C = correct, W = wrong, U = unclear in the round-2 review. `Now` is what this head does with the row. "
              "A kept row cites the line where the cited function names the tag as a string literal (a reader that "
              "asks the data for that tag); a row that went back to `todo` has no such read.", "",
              "| Tag | Class | Review | Now | Literal read (file:line) | Why it reaches the class |", "|---|---|---|---|---|---|"]
    for tag, name, verdict in REVIEWED_ROWS:
        found = [r for r in all_rows if fold(r["tag"]) == fold(tag) and r["classes"] == [name]]
        if not found:
            lines.append(f"| `{tag}` | {name} | {verdict} | no row | - | - |")
            continue
        row = found[0]
        if row.get("basis") == BASIS:
            reads = ", ".join(dict.fromkeys(f"`{source_line(root, t['code'], row['tag'])}`" for t in row["applied"]))
            cites = sorted({c for t in row["applied"] for c in citing_classes(all_rows, row["tag"], t["code"])}, key=fold)
            lines.append(f"| `{tag}` | {name} | {verdict} | kept: consumer-auto | {reads} | "
                         f"{class_kind(name)}; same read is cited for {', '.join(cites[:4])} |")
        else:
            reason = EXCLUSION_TEXT.get(why.get((fold(tag), name), ""), "does not move under the round-3 rules")
            lines.append(f"| `{tag}` | {name} | {verdict} | back to {row['status']} ({row.get('basis')}) | - | {reason} |")
    return "\n".join(lines) + "\n"

def summary(moves, excluded, rows) -> list[str]:
    names = {fold(r["tag"]).rsplit("/", 1)[-1] for r, _ in moves}
    lines = [f"consumer pass: {len(moves)} rows to move ({len(names)} tag names), "
             f"{sum(len(r['classes']) for r, _ in moves)} pairs"]
    lines.append("by class group of the moved rows (top 8): " + ", ".join(
        f"{c} {n}" for c, n in Counter(c for r, _ in moves for c in r["classes"]).most_common(8)))
    lines.append("top tag names: " + ", ".join(
        f"{n} {c}" for n, c in Counter(fold(r["tag"]).rsplit("/", 1)[-1] for r, _ in moves).most_common(8)))
    lines.append("excluded:")
    for reason, items in sorted(excluded.items()):
        top = Counter(fold(r["tag"]).rsplit("/", 1)[-1] for r in items).most_common(6)
        lines.append(f"  {reason}: {len(items)} rows, {len({fold(r['tag']) for r in items})} tag paths; top "
                     + ", ".join(f"{n} {c}" for n, c in top))
    return lines


def main(argv: Iterable[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--statuses", type=Path, default=ROOT / "docs/tag-coverage/statuses.json")
    parser.add_argument("--dry-run", action="store_true", help="print the counts and exclusions, write nothing")
    parser.add_argument("--exclusions-out", type=Path, help="write the full exclusion list (tag, classes, reason) as JSON")
    parser.add_argument("--sample", type=int, metavar="N", help="write N random moved rows to --sample-out")
    parser.add_argument("--seed", type=int, default=1201)
    parser.add_argument("--sample-out", type=Path)
    args = parser.parse_args(argv)
    shards = tr.registry_shards(args.statuses)
    rows = [row for _path, shard in shards for row in shard["rows"]]
    if args.sample:
        if not args.sample_out:
            parser.error("--sample needs --sample-out")
        chosen = sample_rows(rows, args.sample, args.seed)
        tr.write_text(args.sample_out, sample_text(chosen, args.sample, args.seed, rows))
        print(f"wrote {len(chosen)} sampled rows to {args.sample_out}")
        return 0
    moves, excluded = plan(rows)
    print("\n".join(summary(moves, excluded, rows)))
    if args.exclusions_out:
        tr.write_text(args.exclusions_out, json.dumps(
            {reason: [{"tag": r["tag"], "classes": r["classes"]} for r in items]
             for reason, items in sorted(excluded.items())}, indent=1) + "\n")
    if args.dry_run:
        return 0
    apply_moves(moves)
    for path, shard in shards:
        shard["rows"].sort(key=tr.row_order)
        text = tr.dumps_registry(shard)
        if path.read_text(encoding="utf-8") != text:
            tr.write_text(path, text)
    print(f"moved {len(moves)} rows to applied with basis {BASIS}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
