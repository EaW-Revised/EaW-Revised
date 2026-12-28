#!/usr/bin/env python3
"""Refresh the FoC space-skirmish roster and its mechanic evidence (UC-01..06)."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import sys
import xml.etree.ElementTree as ET
from collections import Counter, defaultdict, deque
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.inventory.corpus import Corpus, CorpusError
from tools.inventory.tag_registry import load_registry


from tools.inventory.census_catalog import (
    FACTIONS,
    PADS,
    REGISTRIES,
    REGENERATE,
    RUNTIME,
    PRESENTATION,
    tokens,
    text,
    fields,
    Catalog,
    value,
    menu,
    abilities,
    dependencies,
    selected_fields,
    weapon,
)
from tools.inventory.census_review import (
    rule_index,
    region_digest,
    changed_fingerprints,
)
from tools.inventory.census_mechanics import (
    tag_family,
    committed_display_ids,
    stable_display_ids,
)
from tools.inventory.census_report import (
    encode,
    write_text,
    doc_tables,
    refresh_doc,
    proposed_issues,
)


def moved_message(names):
    return ("Reviewed fingerprints moved: " + ", ".join(names) +
            ". Re-review these consumers and update data/census/mechanic-review.json; "
            "then regenerate with EAWR_EAW_GAME_ROOT set: " + REGENERATE)


def census(game_root, moved=None):
    """The census. A moved reviewed region stops it, unless the caller passes a list to collect the moved ones."""
    review = json.loads((ROOT / "data/census/mechanic-review.json").read_text(encoding="utf-8"))
    review_changes = changed_fingerprints(review)
    if moved is not None:
        moved.extend(review_changes)
    elif review_changes:
        raise ValueError(moved_message(review_changes))
    catalog = Catalog(game_root)
    registry = load_registry(ROOT / "docs/tag-coverage/statuses.json")
    pairs = {(cls.lower(), row["tag"].lower()): row for row in registry["rows"] for cls in row["classes"]}
    rules, titles, gaps, tag_rules = rule_index()
    roster = {}
    roots = []
    stations = []
    queue = deque()
    def obtain(name, faction, route):
        obj = catalog.resolve(name)
        key = obj["id"]
        if key not in roster:
            roster[key] = {"id": key, "class": obj["class"], "source": obj["source"],
                           "variant_chain": obj["variant_chain"], "factions": [], "acquisition": []}
            queue.append(key)
        row = roster[key]
        if faction not in row["factions"]:
            row["factions"].append(faction)
        if route not in row["acquisition"]:
            row["acquisition"].append(route)
    for faction in FACTIONS:
        for level in range(1, 6):
            station = catalog.resolve(f"Skirmish_{faction}_Star_Base_{level}")
            entries = menu(station)
            stations.append({"id": station["id"], "faction": faction, "level": level,
                             "menu": [n for f, n in entries if f == faction]})
            obtain(station["id"], faction, {"route": "station", "level": level})
            roots.append(station["id"])
            for f, name in entries:
                obtain(name, f, {"route": "station_menu", "producer": station["id"], "level": level})
                roots.append(catalog.resolve(name)["id"])
        faction_data = catalog.resolve(faction)
        for name in tokens(value(faction_data, "Space_Skirmish_AI_Default_Forces") or ""):
            obtain(name, faction, {"route": "starting_force", "tag": "Space_Skirmish_AI_Default_Forces"})
            roots.append(catalog.resolve(name)["id"])
    for name in PADS:
        pad = catalog.resolve(name)
        for faction in FACTIONS:
            obtain(name, faction, {"route": "map_capture"})
        roots.append(pad["id"])
        for faction, name in menu(pad):
            obtain(name, faction, {"route": "pad_menu", "producer": pad["id"]})
            roots.append(catalog.resolve(name)["id"])
    while queue:
        name = queue.popleft()
        obj = catalog.resolve(name)
        row = roster[name]
        unit, special = abilities(obj)
        edges = dependencies(catalog, obj, unit, special)
        row.update({"category": tokens(value(obj, "CategoryMask") or ""),
                    "authored_affiliation": tokens(value(obj, "Affiliation") or ""),
                    "catalog_namespace_collision": name.lower() in catalog.nested,
                    "authored_tech_level": value(obj, "Tech_Level"),
                    "authored_required_station_level": value(obj, "Required_Star_Base_Level"),
                    "cost": value(obj, "Tactical_Build_Cost_Multiplayer"),
                    "build_seconds": value(obj, "Tactical_Build_Time_Seconds"),
                    "production_queue": value(obj, "Tactical_Production_Queue"),
                    "population": value(obj, "Population_Value"),
                    "behaviours": sorted(set(tokens(value(obj, "Behavior") or "") + tokens(value(obj, "SpaceBehavior") or ""))),
                    "locomotors": sorted({b for b in tokens(value(obj, "SpaceBehavior") or "") + tokens(value(obj, "Behavior") or "") if "LOCOMOTOR" in b}),
                    "weapons": weapon(catalog, obj), "unit_abilities": unit,
                    "special_abilities": special, "dependencies": edges, "special_tags": selected_fields(obj)})
        if obj["id"] not in {s["id"] for s in stations} and obj["id"] not in PADS:
            for faction, produced in menu(obj):
                obtain(produced, faction, {"route": "producer_menu", "producer": obj["id"]})
                roots.append(catalog.resolve(produced)["id"])
        row["menu"] = [{"faction": f, "object": n} for f, n in menu(obj)]
        for edge in edges:
            for faction in list(row["factions"]):
                obtain(edge["object"], faction, {"route": edge["relation"], "parent": name,
                                                "tag": edge["tag"], "count": edge["count"]})
    # Propagate faction reachability even when a shared dependency was first expanded
    # before a second faction's merchant menu reached it.
    changed = True
    while changed:
        changed = False
        for row in list(roster.values()):
            for edge in row["dependencies"]:
                for faction in list(row["factions"]):
                    target = roster[edge["object"]]
                    if faction not in target["factions"]:
                        obtain(edge["object"], faction, {"route": edge["relation"], "parent": row["id"], "tag": edge["tag"], "count": edge["count"]})
                        changed = True
    mechanics = {}
    def mechanic(key, title, status, reason, evidence=(), rule_ids=(), ticket=None, size="M"):
        if key not in mechanics:
            mechanics[key] = {"id": key, "title": title, "status": status, "reason": reason,
                              "code": sorted(set(evidence)), "rules": sorted(set(rule_ids)),
                              "legacy_ticket": ticket, "rough_size": size,
                              "direct_units": [], "affected_units": [], "registry_evidence": [],
                              "walk_gaps": gaps.get(ticket, [])}
        elif key.startswith("special-handler:"):
            current = mechanics[key]
            current["code"] = sorted(set(current["code"]) | set(evidence))
            current["rules"] = sorted(set(current["rules"]) | set(rule_ids))
            if reason not in current["reason"]:
                current["reason"] += " " + reason
        return key
    priority = {"implemented": 0, "unknown": 1, "partial": 2, "missing": 3}
    def need(row, key, status=None):
        row.setdefault("needs", [])
        row.setdefault("need_status", {})
        status = status or mechanics[key]["status"]
        old = row["need_status"].get(key, "implemented")
        row["need_status"][key] = max((old, status), key=priority.get)
        if key not in row["needs"]:
            row["needs"].append(key)
            mechanics[key]["direct_units"].append(row["id"])
    for row in roster.values():
        observations = list(row["special_tags"])
        for hp in row["weapons"]["hardpoints"]:
            observations.extend(hp["fields"])
        for p in row["weapons"]["projectiles"]:
            observations.extend(p["fields"])
        for ability in row["unit_abilities"] + row["special_abilities"]:
            base = "Unit_Abilities_Data/Unit_Ability/" if ability in row["unit_abilities"] else "Abilities/" + ability["handler"] + "/"
            observations.extend({"tag": base + tag, "registry_class": ability["registry_class"], "value": v}
                                for tag, vals in ability["fields"].items() if not PRESENTATION.search(tag) for v in vals)
        for obs in observations:
            if not obs["value"]:
                continue
            pair = (obs["registry_class"].lower(), obs["tag"].lower())
            entry = pairs.get(pair)
            if entry is None:
                key = mechanic("unregistered:" + "/".join(pair), "Unclassified " + obs["tag"], "unknown",
                                "No exact class/tag registry row; data presence does not prove a consumer.")
                need(row, key)
                continue
            status = entry["status"]
            if status in ("foc-ignores", "land-or-galactic", "presentation-later", "multiplayer", "deferred", "by-design"):
                row.setdefault("excluded_tags", []).append({"class": obs["registry_class"], "tag": obs["tag"],
                    "registry_status": status, "reason": entry.get("note", entry.get("evidence", "registry scope decision"))})
                continue
            ticket = entry.get("ticket")
            area = entry.get("area", "unclassified")
            family = tag_family(obs["tag"])
            key = "registry:" + area + ":" + (str(ticket) if ticket else "applied") + ":" + family.replace(" ", "-")
            code = [e["code"] for e in entry.get("applied", [])]
            ids = [r for e in entry.get("applied", []) for r in e.get("rules", [])]
            ids += sorted(tag_rules.get(obs["tag"].lower().split("/")[-1], set()))
            mapped = "implemented" if status == "applied" and code else "partial" if status == "partial" else "missing"
            if status == "todo" and not ids:
                mapped = "unknown"
            kind = ("squadron" if row["class"] == "Squadron" else "craft" if "FIGHTER_LOCOMOTOR" in row["behaviours"]
                    else "station" if "DUMMY_STAR_BASE" in row["behaviours"] else "ship")
            if status == "partial" and entry.get("missing_types") and kind not in entry["missing_types"]:
                mapped = "implemented"
            title = family.capitalize() + " â€” " + titles.get(ticket, area + " application")
            reason = "Registry application evidence, scoped to listed class/tag pairs; missing/partial fields are listed in registry_evidence. This is not a per-unit runtime verdict."
            mechanic(key, title, mapped, reason, code, ids, ticket)
            m = mechanics[key]
            m["code"] = sorted(set(m["code"] + code))
            m["rules"] = sorted(set(m["rules"] + ids))
            if mapped == "missing" and m["status"] == "implemented" or mapped == "implemented" and m["status"] == "missing":
                m["status"] = "partial"
            elif mapped == "partial":
                m["status"] = "partial"
            evidence = {"class": obs["registry_class"], "tag": obs["tag"], "status": status,
                        "census_status": mapped,
                        "basis": entry.get("basis"), "missing_types": entry.get("missing_types", []),
                        "note": entry.get("note"), "applied": entry.get("applied", [])}
            if evidence not in m["registry_evidence"]:
                m["registry_evidence"].append(evidence)
            need(row, key, mapped)
        handler_needs(row, mechanic, need)
    # A purchase needs the mechanics of its deployed objects, containers and spawns.
    for row in roster.values():
        closure = dict(row.get("need_status", {}))
        visited = set()
        todo = [row["id"]]
        while todo:
            name = todo.pop()
            if name in visited:
                continue
            visited.add(name)
            child = roster[name]
            for key, status in child.get("need_status", {}).items():
                closure[key] = max((closure.get(key, "implemented"), status), key=priority.get)
            todo.extend(e["object"] for e in child["dependencies"])
        row["needs_including_dependencies"] = sorted(closure)
        row["need_status_including_dependencies"] = dict(sorted(closure.items()))
        for key, status in closure.items():
            if status in ("missing", "partial"):
                mechanics[key]["affected_units"].append(row["id"])
        row["status"] = max(closure.values(), key=priority.get, default="unknown")
        row["needs"] = sorted(row.get("needs", []))
        row["factions"].sort()
        row["acquisition"].sort(key=lambda a: json.dumps(a, sort_keys=True))
        row["excluded_tags"] = sorted({json.dumps(t, sort_keys=True) for t in row.get("excluded_tags", [])})
        row["excluded_tags"] = [json.loads(t) for t in row["excluded_tags"]]
    for m in mechanics.values():
        m["direct_units"] = sorted(set(m["direct_units"]))
        m["status"] = max((roster[n]["need_status"][m["id"]] for n in m["direct_units"]),
                          key=priority.get, default="unknown")
        if any(e.get("census_status") == "unknown" for e in m["registry_evidence"]):
            m["reason"] += " Some todo inputs have no space-consumption rule in the walks: their relevance stays unknown, and they do not count as confirmed blockers."
        m["affected_units"] = sorted(set(m["affected_units"]))
        m["affected_obtainable_roots"] = sorted(set(m["affected_units"]) & set(roots))
        m["units_blocked"] = len(m["affected_units"]) if m["status"] in ("missing", "partial") else 0
        m["registry_evidence"].sort(key=lambda e: (e["class"], e["tag"]))
    display_ids, retired = stable_display_ids(mechanics, committed_display_ids(ROOT / "data/census/space-units.json"))
    for key, display_id in display_ids.items():
        mechanics[key]["display_id"] = display_id
    ordered = sorted(mechanics.values(), key=lambda m: (-m["units_blocked"], m["title"], m["id"]))
    weapon_defs = {"hardpoints": {}, "projectiles": {}}
    for row in roster.values():
        for category in weapon_defs:
            records = row["weapons"][category]
            for record in records:
                weapon_defs[category][record["id"]] = record
            row["weapons"][category] = [r["id"] for r in records]
    return {"schema_version": 1, "profile": "foc", "scope_rules": ["UC-01", "UC-02", "UC-03", "UC-04", "UC-05", "UC-06"],
            "mechanic_review": {"changed_code": [], "source": "data/census/mechanic-review.json"},
            "catalog_namespace_collisions": sorted(catalog.defs[k]["id"] for k in catalog.nested if k in catalog.defs),
            "inputs": [{"logical_path": p, "sha256": h} for p, h in sorted(catalog.hashes.items())],
            "stations": stations, "obtainable_roots": sorted(set(roots)),
            "weapon_definitions": {k: dict(sorted(v.items())) for k, v in weapon_defs.items()},
            "units": sorted(roster.values(), key=lambda r: r["id"].lower()), "mechanics": ordered,
            **({"retired_mechanics": retired} if retired else {})}


def handler_needs(row, mechanic, need):
    def add(key, title, status, reason, code=(), rules=(), ticket=None, size="M"):
        need(row, mechanic(key, title, status, reason, code, rules, ticket, size), status)
    generic = {"DEFEND", "TURBO", "POWER_TO_WEAPONS", "SPOILER_LOCK", "ION_CANNON_SHOT", "INVULNERABILITY", "BARRAGE", "LURE"}
    special_rules = {
        "Combat_Bonus_Ability": (["WPR-51", "WHE-11", "WHE-20"], 937),
        "Starbase_Upgrade_Ability": (["WPR-52"], 540),
        "Income_Stream_Ability": (["WPR-11", "WBP-22", "WBP-26"], 541),
        "Income_Stream_Mod_Ability": (["WBP-24", "WBP-25"], 996),
        "Concentrate_Fire_Attack_Ability": (["WHE-24", "WHE-25"], 939),
        "Energy_Weapon_Attack_Ability": (["WHE-26"], 940),
        "Tractor_Beam_Attack_Ability": (["WHE-27"], 940),
        "Sensor_Jamming_Ability": (["WHE-31", "WHE-32"], 943),
        "Corrupt_Systems_Ability": (["WHE-33", "WHE-34"], 945),
        "Blast_Ability": (["WHE-35", "WHE-36"], 946),
        "Force_Healing_Ability": (["WBP-21"], 760),
    }
    type_rules = {
        "HUNT": (["WAB-50", "WAB-56"], None),
        "INVULNERABILITY": (["WHE-22"], 938),
        "CONCENTRATE_FIRE": (["WHE-24", "WHE-25"], 939),
        "ENERGY_WEAPON": (["WHE-26"], 940),
        "TRACTOR_BEAM": (["WHE-27"], 940),
        "WEAKEN_ENEMY": (["WHE-28"], 941),
        "HARMONIC_BOMB": (["WHE-29"], 941),
        "REPLENISH_WINGMEN": (["WHE-30"], 942),
        "SENSOR_JAMMING": (["WHE-31", "WHE-32"], 943),
        "CORRUPT_SYSTEMS": (["WHE-33", "WHE-34"], 945),
        "BLAST": (["WHE-35", "WHE-36"], 946),
        "STEALTH": (["WHE-37"], 946),
    }
    # UC-03: reviewed runtime consumers, rather than the original power-mode-only
    # dispatch list. These verdicts retain the existing tracking ownership.
    services = {
        "HUNT": ("partial", "Patrol destinations, leader service and coordinated attack-moves exist. WAB G-1 still lacks on-fire cadence, camera bounds and full queued/uninterruptible-order state.", ("WAB-50", "WAB-54", "WAB-56")),
        "CONCENTRATE_FIRE": ("partial", "Named activation recruits same-owner attackers and installs source/category target defense and speed effects. WAB-36 retains command-stage autofire instead of targeting-stage activation; ordinary queued ability-range approach remains unmodelled.", ("WHE-24", "WHE-25", "WAB-36")),
        "ENERGY_WEAPON": ("partial", "Named beam admission, hardpoint selection, per-frame direct damage and release exist. WHE U-09 retains timer scaling and simultaneous cancellation/source-loss qualification; beam audio remains deferred.", ("WHE-26", "WHE-57", "WHE-58", "WHE-59")),
        "TRACTOR_BEAM": ("partial", "Named beam admission, source/category speed reduction, held state and release exist. WHE U-09 retains the locomotor exclusion, timer scaling and simultaneous cancellation/source-loss qualification.", ("WHE-27", "WHE-57", "WHE-58", "WHE-60")),
        "WEAKEN_ENEMY": ("partial", "Point spawning, detonation and timed source/category damage and defense contributions exist, including signed damage reductions. WHE U-10 retains the cancellation and activation boundary qualification.", ("WHE-28", "WHE-61", "WHE-62")),
        "HARMONIC_BOMB": ("partial", "Source-position spawning, authored countdown, area-blast handoff and recharge exist. Harmonic cancellation and AI autofire remain WHE U-10.", ("WHE-29", "WHE-61", "WHE-62")),
        "REPLENISH_WINGMEN": ("partial", "Member-dispatched replenishment preserves survivors, appends authored escorts and conditionally recharges. Automatic activation policy and deletion/service races remain WHE U-08; a container declaration is display data.", ("WHE-30", "WHE-63", "WHE-64", "WHE-70")),
        "SENSOR_JAMMING": ("partial", "Named manual and automatic handlers stamp recipients, refresh combat-automatic counters and keep independent holder registrations. Cross-object ordering remains FD-75 and manager reapplication after nebula exit remains UFS-38.", ("WHE-31", "WHE-32", "WJM-01", "WJM-02", "WJM-03", "WJM-04")),
        "CORRUPT_SYSTEMS": ("partial", "Point activation, recipient collection, shield drain, fixed inaccuracy and expiry recharge exist. The native IG-2000 script adapter retains an unverified relative service phase (WHE-67).", ("WHE-33", "WHE-34", "WHE-65", "WHE-66", "WHE-67", "WHE-69")),
        "STEALTH": ("implemented", "Named cloak activation, independent duration, detection and hostile visibility gates exist; held battlefield upgrades modify cloak duration. Other handler and lifecycle needs remain separate.", ("WST-01", "WST-03", "WST-04", "WST-08", "WST-13")),
        "BUZZ_DROIDS": ("partial", "The team container admits point requests and creates the swarm; squadron-listed craft do not receive a duplicate local slot, while eligible solo craft retain one. Movement admission, cancellation and marker detach remain WAB-U1/UFS-21; negative authored-data recovery remains WAB-70.", ("WAB-70", "WAB-71", "WAB-77")),
        "LASER_DEFENSE": ("partial", "Named point defence selects and removes eligible shots and publishes authored beams and sound. First-service and object-script phase remain unverified (WLD-03/10); the lightning particle remains presentation-later.", ("WLD-01", "WLD-03", "WLD-10", "WLD-12")),
        "FULL_SALVO": ("partial", "Timed activation scales the authored hardpoint weapon delay without changing damage, range or targeting. Q24 versus float rounding retains the WAB U-01 timing boundary; same-named nested autofire fallback remains unmodelled (WAB-84).", ("WAB-80", "WAB-81", "WAB-82", "WAB-84")),
        "SELF_DESTRUCT": ("partial", "Authored countdown, movement-stop control, owner destruction and optional spawned blast exist. A type-authored self-destruct clip and the same-named nested autofire fallback remain unmodelled (WSD-11/12).", ("WSD-01", "WSD-02", "WSD-11", "WSD-12")),
        "LEECH_SHIELDS": ("partial", "Named target/range admission and shield-transfer beam service exist with source-specific termination. WLS-03 and WHD-02 retain the recharge/source-loss boundary and WAB-36 retains command-stage autofire.", ("WLS-01", "WLS-03", "WHD-02", "WAB-36")),
    }
    for ability in row["unit_abilities"]:
        kind = ability["type"]
        ids, ticket = type_rules.get(kind, (["UC-03"], 760))
        if kind == "BLAST" and row["id"] == "The_Peacebringer":
            add("unit-ability:" + kind, kind + " ability", "partial",
                "RG-03 admits Peacebringer only. Named BLAST initiation starts recharge and counts admitted charge polls; completion snapshots enabled SPECIAL guns, successful shots consume the shared budget and scale direct instance damage only. Empty authored effects remain empty. Broader inter-object firing order FD-56 and exceptional callbacks UFS-30 remain deferred.",
                ("src/units/unit_abilities.cpp#ability_table", "src/sim/tactical/session_abilities.cpp#service_blast",
                 "src/sim/tactical/combat_fire.cpp#attempt", "src/sim/tactical/session_step_combat.cpp#fired_charged_shot"),
                ("RG-03", "WHE-35", "WHE-36", "WAD-31", "WAD-34", "WAD-35", "WAD-36", "WAD-37"), 946)
            continue
        if kind in {"CLUSTER_BOMB", "FOW_REVEAL_PING"}:
            rules = ("WCB-01", "WCB-02", "WCB-03", "FS-29", "FC-57", "FC-58", "FD-47") if kind == "CLUSTER_BOMB" else ("WFP-01", "WFP-02", "WFP-03")
            reason = ("Named self-targeted handler launches real projectiles in fixed ring order and starts recharge. "
                      "The MC30 previous-sample self-trigger follows FS-29/FC-57/58 and FD-47; general lifecycle and the "
                      "post-movement proximity seam remain UFS-27. Travel/countdown fidelity remains separate."
                      if kind == "CLUSTER_BOMB" else
                      "Unlimited point activation creates the owner's invisible projectile and starts recharge. "
                      "Its live reveal source ends on the first flight step (WFP-03), then ordinary fog regrows; "
                      "WFP-U1 regrowth appearance remains capture-needed.")
            add("unit-ability:" + kind, kind + " ability", "partial", reason,
                ("src/units/unit_abilities.cpp#ability_table", "src/sim/tactical/session_step_commands.cpp#apply_ability",
                 "src/sim/tactical/session_step_combat.cpp#projectile_inputs", "src/sim/tactical/session_step_finish.cpp#projectile-reveal-sources")
                + (("src/sim/tactical/session_abilities.cpp#service_mc30",) if kind == "CLUSTER_BOMB" else ()), rules)
            continue
        if kind == "INTERDICT":
            add("unit-ability:" + kind, kind + " ability", "partial",
                "Manual deployment gates on the gravity-well hardpoint, halts movement and applies the authored lock and optional timer; the viewer shows and drains pgw. Generator-loss deactivation and facing lock are inferred, unverified host choices. Radar alerts have no presentation consumer; retreat prevention is not implemented; no verified skirmish consumer (WIN-U1). Active_By_Default structure activation remains separate.",
                ("src/units/unit_abilities.cpp#ability_table", "src/sim/tactical/abilities.cpp#ability_movement_disabled",
                 "src/sim/tactical/session_abilities.cpp#ability_gate", "apps/viewer/src/unit_emitters_frame.cpp#modes_of"),
                ("WIN-01", "WIN-02", "WIN-04", "WIN-U1", "BP-73"), 2190)
            continue
        if kind == "MISSILE_SHIELD":
            add("unit-ability:" + kind, kind + " ability", "partial",
                "Deployment halts movement, applies the authored lock, radius and optional timer, and shows/drains prs. Facing lock is an inferred, unverified host choice. Existing indexed projectile defence redirects direct flight and repaths rocket entry in source registration order; lasers, zero-turn projectiles and guided missile-path behavior remain unverified (WMS-U1). Deploy/undeploy for deployable types is not implemented (WMS-02); stock Interdictor has no deployment tags.",
                ("src/units/unit_abilities.cpp#ability_table", "src/sim/tactical/abilities.cpp#ability_movement_disabled",
                 "src/sim/tactical/projectiles.cpp#repath_rocket", "apps/viewer/src/unit_emitters_frame.cpp#modes_of"),
                ("WMS-01", "WMS-02", "WMS-03", "WMS-04", "WMS-U1", "WPJ-17", "RFL-07", "BP-73"), 2190)
            continue
        if kind in generic:
            if kind == "BARRAGE":
                add("unit-ability:" + kind, kind + " ability", "partial",
                    "Point activation, enemy target proxy and ordinary projectile/rate/accuracy overrides exist. Broadside and Marauder pass RG-03; their enabled HUD buttons dispatch world-point area commands. Area-decal presentation and U-07 retail captures remain separate fidelity work.",
                    ("src/units/unit_abilities.cpp#ability_table", "src/sim/tactical/session_step_commands.cpp#apply_area_ability",
                     "src/sim/tactical/combat_fire.cpp#attempt", "src/presentation/ui/command_sink.cpp#command_payload",
                     "apps/viewer/src/battle_input_commands.cpp#left_release"), ("WAD-38", "BARR-01"), 1074)
            elif kind == "LURE":
                add("unit-ability:" + kind, kind + " ability", "partial",
                    "RG-03 admits the squadron and craft buttons. Authored radius, exact target types, pulse timing, enemy-team orders, expiry, recharge and take-damage mode use the WLU service; the viewer shows the team particle. The team-mean particle attachment and integer-frame pulse timing remain documented approximations; the retail comparison is pending.",
                    ("src/units/unit_abilities.cpp#ability_table", "src/sim/tactical/session_step_commands.cpp#lure",
                     "apps/viewer/src/battle_effects_prepare.cpp#prepare_unit_looks"),
                    ("RG-03", "WLU-01", "WLU-02", "WLU-03", "WLU-04", "WLU-05", "WLU-06", "WLU-07", "WLU-08", "WLU-09", "WLU-10"), 2060)
            else:
                add("unit-ability:" + kind, kind + " ability", "implemented",
                    "The supported kind dispatches through the ability table and simulation service; other modifiers and handler-specific paths are separate needs.",
                    ("src/units/unit_abilities.cpp#ability_table", "src/sim/tactical/abilities.cpp#kind_names"), ("AB-04", "WAB-01"))
            damage_modes = [v for v in ability["fields"].get("Mod_Multiplier", [])
                            if tokens(v) and tokens(v)[0] in {"CAUSE_DAMAGE_MULTIPLIER", "TAKE_DAMAGE_MULTIPLIER", "SCATTER_RADIUS_MULTIPLIER", "FIRE_RATE_MULTIPLIER"}]
            unsupported = [v for v in ability["fields"].get("Mod_Multiplier", [])
                           if tokens(v) and tokens(v)[0] not in {"WEAPON_DELAY_MULTIPLIER", "SHIELD_REGEN_MULTIPLIER",
                               "SHIELD_REGEN_INTERVAL_MULTIPLIER", "ENERGY_REGEN_MULTIPLIER", "ENERGY_REGEN_INTERVAL_MULTIPLIER", "SPEED_MULTIPLIER",
                               "CAUSE_DAMAGE_MULTIPLIER", "TAKE_DAMAGE_MULTIPLIER", "SCATTER_RADIUS_MULTIPLIER", "FIRE_RATE_MULTIPLIER"}]
            if damage_modes and not unsupported:
                add("ability-damage-modifiers", "Cause/take damage ability modifiers", "implemented",
                    "Current active modes feed ordinary damage before diminishing firepower, defense and armor; the Falcon zero mode is independent of arrival protection.",
                    ("src/units/unit_abilities.cpp#ability_table", "src/sim/tactical/damage.cpp#apply_hit",
                     "src/sim/tactical/session_abilities.cpp#refresh_damage_modes"), ("WHE-22", "WHE-51", "WHE-52"))
            if unsupported:
                add("ability-other-modifiers", "Unsupported ability modifiers", "partial",
                    "Recognized modifiers are applied; unknown modifier names are ignored without discarding the ability. Those authored effects have no supported consumer (AB-26).",
                    ("src/units/unit_abilities.cpp#ability_table",), ("WHE-22",), 938)
            add("ability-plan-events", "Ability ready/finished plan events", "partial",
                "Countdown services exist; the ability walk identifies missing AI plan notifications.",
                ("src/sim/tactical/abilities.cpp#expire_abilities", "src/script/foc/ai_taskforces.cpp#service_taskforce_events"), ("WAB-34",), None, "S")
        elif kind in services:
            status, reason, rules = services[kind]
            add("unit-ability:" + kind, kind + " ability", status, reason,
                ("src/units/unit_abilities.cpp#ability_table", "src/sim/tactical/abilities.cpp#ability_service",
                 "src/sim/tactical/session_cmd_abilities.cpp#apply_ability"), rules, ticket)
        else:
            add("unit-ability:" + kind, kind + " ability", "missing",
                "Not in the supported simulation dispatch; the loader skips unsupported kinds. UC-03 records data-only handlers whose complete original service remains unverified.",
                ("src/sim/tactical/abilities.cpp#kind_names", "src/units/unit_abilities.cpp#ability_table"), ids, ticket)
    for ability in row["special_abilities"]:
        styles = ability["fields"].get("Activation_Style", [])
        if styles and all(s.lower().startswith(("galactic", "land", "ground")) for s in styles):
            ability["scope"] = "land-or-galactic"
            continue
        handler = ability["handler"]
        ids, ticket = special_rules.get(handler, (["UC-03"], 760))
        if handler == "Cluster_Bomb_Ability":
            add("special-handler:" + handler, handler + " handler", "partial",
                "Named User_Input handler launches the authored ring and countdown. MC30 previous-sample autofire follows FS-29/FC-57/58 and FD-47; travel/countdown fidelity and the post-movement proximity seam remain UFS-27.",
                ("src/units/unit_tables_profiles.cpp#load_abilities", "src/sim/tactical/session_step_commands.cpp#apply_ability"),
                ("WCB-01", "WCB-02", "WCB-03", "FS-29", "FC-57", "FC-58", "FD-47"))
            continue
        implemented = handler == "Ion_Cannon_Shot_Attack_Ability"
        partial = handler == "Income_Stream_Ability"
        reason = ("Team ion-shot state and projectile override are applied." if implemented else
                  "Station and completed-mine streams pay using live ownership, named enablement and authored allied/owner sharing. Held automatic upgrades pay on the next income pass. WIS-02 retains hit-absorption/pre-hit deviations, WIS-03/04 lack Special_Attack/User_Input starts, and U-BP-1/3 retain completion-race/allied observation qualification." if partial else
                  "The special handler has no complete tactical service for this object. Handler parameters alone do not implement it; UC-03 marks data-only service semantics unverified.")
        code = ["src/units/unit_tables_profiles.cpp#load_abilities", "src/units/unit_abilities.cpp#ability_table"]
        if handler == "Income_Stream_Ability":
            code += ["src/sim/tactical/session_step_economy.cpp#economy"]
            ids += ["WPR-15", "WPR-16", "WBP-23", "WIS-01", "WIS-02", "WIS-03", "WIS-04", "WIS-05"]
        service_handlers = {
            "Concentrate_Fire_Attack_Ability": "CONCENTRATE_FIRE", "Energy_Weapon_Attack_Ability": "ENERGY_WEAPON",
            "Tractor_Beam_Attack_Ability": "TRACTOR_BEAM", "Sensor_Jamming_Ability": "SENSOR_JAMMING",
            "Corrupt_Systems_Ability": "CORRUPT_SYSTEMS", "Stealth_Ability": "STEALTH",
            "Buzz_Droids_Ability": "BUZZ_DROIDS",
        }
        if handler in service_handlers:
            status, reason, rules = services[service_handlers[handler]]
            implemented, partial = status == "implemented", status == "partial"
            ids = list(rules)
            code += ["src/sim/tactical/abilities.cpp#ability_service", "src/sim/tactical/session_cmd_abilities.cpp#apply_ability"]
        if handler in {"Redirect_Blaster_Ability", "Enable_Ability"}:
            partial = True
            reason = "Named enable upgrades and hit-time redirect/block reactions exist with source-specific effects. WRB-05 retains holder-station-loss and absent-enabled-default qualification; WRB-07's turn-to-face option is not modelled."
            ids = ["WRB-01", "WRB-05", "WRB-07", "WRB-10"]
        if handler == "Enable_Radar_Ability":
            implemented = True
            reason = "Automatic named radar permission applies to the owner or authored allies, honors comm-array locks, and withdraws only the removed source. Radar permission remains separate from fog and contact visibility."
            ids = ["WRAD-01", "WRAD-02", "WRAD-03", "WRAD-04", "WHD-05"]
        if handler == "Battlefield_Modifier_Ability" and styles == ["Space_Automatic"]:
            supported = {"Activation_Style", "Initially_Enabled", "Apply_To_All_Allies", "Stacking_Category",
                         "Enable_Special_Weapons", "Reverse_Application_Logic", "Stealth_Duration_Multiplier"}
            unsupported = sorted(set(ability["fields"]) - supported)
            implemented, partial = not unsupported, bool(unsupported)
            reason = "Held battlefield upgrades apply source/category cloak-duration changes and authored special-weapon unlocks; removal withdraws the source."
            if unsupported:
                reason += " Other authored battlefield effects require separate consumers: " + ", ".join(unsupported) + "."
            code += ["src/units/unit_tables_abilities_bonuses.cpp#load_bonus_abilities", "src/skirmish/economy.cpp#economy_rules"]
            ids = ["WST-03", "WSW-07"]
        if handler == "Blast_Ability" and row["id"] == "The_Peacebringer":
            partial = True
            reason = "Peacebringer named user-input handler applies charge polls, shared charged-shot count, authored direct multiplier, phase particles and activation audio. Ordinary target, cooldown and health gates remain; empty stock phase effects have no substitutes. FD-56 broader inter-object order and UFS-30 exceptional callback policy remain deferred."
            code += ["src/sim/tactical/session_abilities.cpp#service_blast", "src/sim/tactical/combat_fire.cpp#attempt",
                     "apps/viewer/src/battle_effects_impacts.cpp#blast_phase", "apps/viewer/src/battle_audio_events.cpp#blast_activate"]
        if handler == "Force_Healing_Ability" and styles in (["Space_Automatic"], ["Skirmish_Automatic"], ["Combat_Automatic"], ["Global_Automatic"]):
            add("special-handler:" + handler, handler.replace("_", " "), "partial",
                "Automatic space healing selects eligible allies by healing-health fraction and repairs live hardpoints or hull, "
                "with authored pulse effects. Stable query ties, competing healers, outside-centre bounds and the late damage phase "
                "remain inferred adapters; exceptional lifecycle interfaces remain UFS-28. Authored tactical automatic modes, including mine self-repair, are admitted; stock inherited mine observations remain U-BP-8.",
                ("src/units/unit_tables_profiles.cpp#load_abilities", "src/sim/tactical/session_abilities.cpp#service_healing",
                 "src/sim/tactical/durability.cpp#heal_health", "apps/viewer/src/live_session_frame.cpp#observe_frame_ability_lights"),
                tuple("WSH-%02d" % index for index in range(1, 11)), 2275)
            continue
        upgrade = row["class"].lower() == "upgradeobject"
        if handler == "Income_Stream_Mod_Ability" and not upgrade:
            targets = {v.strip().lower() for v in ability["fields"].get("Target_Stream_Source", []) if v.strip()}
            if targets <= {row["id"].lower()} and "Income_Additive_Value" in ability["fields"]:
                implemented = True
                reason = "A source-local additive income bonus is projected into its own stream, with named enablement and authored automatic-mode admission; it does not imply a general cross-source modifier service."
                code += ["src/skirmish/economy.cpp#economy_rules", "src/sim/tactical/session_step_economy.cpp#economy"]
                ids += ["WPR-11", "WPR-16"]
        if upgrade and handler == "Starbase_Upgrade_Ability" and styles == ["Skirmish_Automatic"]:
            implemented = True
            reason = "Completed station upgrades replace the logical station, carry held objects, queues and references, raise allied tech and open the next authored menu."
            code += ["src/skirmish/economy.cpp#economy_rules", "src/sim/tactical/session_step_economy.cpp#economy",
                     "src/sim/tactical/session_step_economy.cpp#station_upgrades"]
        elif upgrade and handler == "Income_Stream_Mod_Ability" and (not styles or styles == ["Space_Automatic"]):
            targets = {v.strip().lower() for v in ability["fields"].get("Target_Stream_Source", [])}
            # WBP-25: the six validated stock levels target these loaded space streams.
            # Underworld's second authored list is a ground source, not a missing space effect.
            space_sources = {"empire_mineral_extractor", "rebel_mineral_extractor", "underworld_mineral_extractor"}
            if targets == {"skirmish_ground_mining_facility_u"}:
                ability["scope"] = "land-or-galactic"
                continue
            if len(targets) == 1 and targets <= space_sources:
                supported = {"Activation_Style", "Target_Stream_Source", "Affects_All_Allied_Sources",
                             "Stacking_Category", "Income_Multiplier", "Income_Additive_Value",
                             "Interval_Multiplier", "Reverse_Application_Logic"}
                unsupported = sorted(set(ability["fields"]) - supported)
                implemented, partial = not unsupported, bool(unsupported)
                ids = ["WBP-24", "WBP-25", "WBP-44", "WBP-45", "WBP-46"]
                reason = ("Held mine upgrades discover matching live space streams and apply independent signed category "
                          "winners with immediate/randomized-periodic discovery, no expiry and source-specific withdrawal. "
                          "Mine-host deletion remains U-BP-6; ground and unloaded source targets are outside this consumer.")
                if unsupported:
                    reason += " Authored effects remain unsupported: " + ", ".join(unsupported) + "."
                code += ["src/skirmish/economy.cpp#economy_rules", "src/sim/tactical/session_economy.cpp#service_income_modifiers",
                         "src/sim/tactical/economy.cpp#modified_income_per_frame"]
        elif handler == "Combat_Bonus_Ability" and styles in (["Space_Automatic"], ["Combat_Automatic"]):
            supported = {"Activation_Style", "Applicable_Unit_Types", "Applicable_Unit_Categories", "Stacking_Category",
                         "Health_Bonus_Percentage", "Damage_Bonus_Percentage", "Energy_Pool_Bonus_Percentage",
                         "Shield_Bonus_Percentage", "Defense_Bonus_Percentage", "Movement_Speed_Bonus_Percentage",
                         "Fire_Range_Bonus_Percentage", "Initially_Enabled", "Specific_Faction"}
            unsupported = sorted(set(ability["fields"]) - supported)
            implemented, partial = upgrade and not unsupported, not upgrade or bool(unsupported)
            reason = ("Held upgrade profiles apply allied health, damage, energy, shield, defense, movement and hardpoint fire-range bonuses with signed stacking categories and separate health loss/gain adjustment." if upgrade else
                      "Automatic command sources apply source/category bonuses with authored owner/type/category filters. WHE U-07 retains recharge/build-time consuming formulas and simultaneous source-death/refresh qualification.")
            ids += ["WHE-53", "WHE-54", "WHE-55", "WCB-04"]
            if unsupported:
                reason += " Authored effects remain unsupported: " + ", ".join(unsupported) + ". Purchase admission does not prove these effects."
            code += ["src/skirmish/economy.cpp#economy_rules", "src/sim/tactical/session_economy.cpp#profile_bonuses",
                     "src/sim/tactical/session_step_economy.cpp#bonuses"]
        add("special-handler:" + handler, handler.replace("_", " "),
            "implemented" if implemented else "partial" if partial else "missing", reason, tuple(code), ids, ticket)
    behaviours = set(row["behaviours"])
    if row["id"] == "Krayt_Class_Destroyer":
        add("special-admission:krayt", "Ordinary Krayt SPECIAL admission", "implemented",
            "Reviewed carrier admission uses ordinary assigned-target SPECIAL ion/damage profiles without BLAST. SELF_DESTRUCT is independent; the charged projectile override is not selected by ordinary fire.",
            ("src/units/unit_combat.cpp#weapon_special", "src/sim/tactical/combat_fire.cpp#attempt"),
            ("RG-02", "WAD-31", "WAD-32", "WAD-33", "WAD-35", "WAD-37"))
    if row["id"] in {f"Skirmish_Underworld_Star_Base_{level}" for level in range(3, 6)}:
        add("special-admission:station", "Underworld station SPECIAL admission", "implemented",
            "Reviewed infrastructure admits the manual cannon profile, retaining enabling-upgrade, manual-target/turret and shared player-clock gates. Level-four/five plasma batteries use ordinary weapon service without BLAST. U-08 retail multi-station/alignment qualification remains separate.",
            ("src/units/unit_combat.cpp#weapon_special", "src/sim/tactical/combat_fire.cpp#attempt",
             "src/sim/tactical/session_step_commands.cpp#special_fire"),
            ("RG-02", "WAD-31", "WAD-32", "WAD-39", "WAD-40", "WSW-09", "WSW-14", "WSW-19"))
    if row["class"].lower() == "herocompany" or "SpaceHero" in row["category"] or any("hero_deployment_candidate" == a["route"] for a in row["acquisition"]):
        add("hero-lifecycle", "Hero purchase, deployment and carried identity", "missing",
            "Company relationships and visible identity require a dedicated lifecycle; WHE U-02 leaves company-to-space deployment policy unverified. Candidate links are a conservative census closure.",
            ("src/skirmish/start.cpp#build_start",), ("WHE-01", "WHE-02", "WHE-05", "WHE-07"), 934, "L")
    if row.get("catalog_namespace_collision"):
        add("catalog-ability-name-collision", "Separate object and ability name lookup", "implemented",
            "Production, menus and presentation resolve the game-object namespace; nested ability occurrences remain scoped to their owning object's closest authored layer. Legacy global lookup is retained for inventory tooling.",
            ("src/data/xml_registry.cpp#index_winners", "src/data/xml.cpp#Catalog::find", "src/data/xml_merge.cpp#resolve", "src/units/unit_support.cpp#resolve", "src/units/unit_tables_profiles.cpp#load_abilities"), ("UC-02", "WPR-22"), None, "S")
    levels = [a["level"] for a in row["acquisition"] if a["route"] in ("station_menu", "station")]
    if levels and min(levels) > 1:
        add("station-unlocks", "Station level-up and menu unlocks", "implemented",
            "WPR-52 station replacement and allied tech progression open these authored menus; their deployed units' combat and lifecycle needs remain separate.",
            ("src/skirmish/economy.cpp#economy_rules", "src/sim/tactical/session_step_economy.cpp#economy",
             "src/sim/tactical/session_step_economy.cpp#station_upgrades"), ("WPR-50", "WPR-52"), 540, "L")
    if behaviours & {"CAPTURE_POINT", "TACTICAL_BUILD_OBJECTS", "TACTICAL_UNDER_CONSTRUCTION"} or any(a["route"] in ("pad_menu", "constructed") for a in row["acquisition"]):
        add("pad-lifecycle", "Captured pad construction and completed combat objects", "partial",
            "Live pads admit damageable construction, completion with carried health fraction, linked combat children and live-builder ownership. Deferred respawn and controller/default activation are applied. U-BP-1 retains cross-object projectile/completion ordering and U-BP-5 wider direct-parent deletion policy.",
            ("src/skirmish/start.cpp#build_start", "src/sim/tactical/session_step_economy.cpp#pad_lifecycle",
             "src/sim/tactical/pads.cpp#respawn_after_death"), ("WBP-01", "WBP-09", "WBP-18", "WBP-19", "WBP-43", "WBP-49"), 541, "L")
    if "TACTICAL_SELL" in behaviours:
        add("satellite-sale", "Satellite sale and empty-pad preservation", "missing",
            "The exact-owner sell/refund/parent-link path is a build-pad walk gap.", (), ("WBP-30", "WBP-32"), 998)
    if "SPAWN_SQUADRON" in behaviours:
        higher_tech = any(re.fullmatch(r"(?:Starting|Reserve)_Spawned_Units_Tech_[1-9]", t["tag"]) for t in row["special_tags"])
        add("carrier-service", "Carrier launch and reserve replacement", "partial" if higher_tech else "implemented",
            "Authored Tech_0..5 lists load and owner technology selects the hangar tier; an empty tier retries after technology changes while a populated tier is retained. Manual deployment shares readiness/reserve service. Same-frame technology-change ordering remains an unsourced FD seam; high-tech users retain partial status.",
            ("src/units/unit_tables_profiles.cpp#load_spawner", "src/sim/tactical/fighters_spawner.cpp#service_spawner",
             "src/sim/tactical/session_step_fighters.cpp#hangar_lifecycle"), ("FL-03", "FL-18", "WSL-11", "UC-04"), 651)
    if "ASTEROID_FIELD_DAMAGE" in behaviours:
        add("asteroid-damage", "Asteroid contact damage service", "implemented",
            "Opted-in frigate/capital layers service center-XY contact every frame with independent field rolls and ordinary hardpoint damage; failed layer/locomotor/scalar gates retain cached contact.",
            ("src/units/unit_motion.cpp#append_avoidance_footprints", "src/sim/tactical/session_step_systems.cpp#systems", "src/sim/tactical/damage.cpp#apply_hit"),
            ("WHZ-10", "WHZ-11", "WHZ-12", "WHZ-13", "WHZ-14"), 924)
    if "NEBULA" in behaviours:
        add("nebula-contact", "Nebula contact, ability and weapon gates", "missing",
            "The hazard walk identifies missing contact windows and weapon/ability cancellation adapters.",
            (), ("WHZ-20", "WHZ-21", "WHZ-24"), 925)
    if "LURE" in behaviours:
        add("behaviour:LURE", "LURE service", "implemented",
            "The partitioned target service stages authored per-craft pulses and commits enemy-team attack orders in ascending craft order.",
            ("src/sim/tactical/session_step_commands.cpp#lure",), ("WLU-02", "WLU-03", "WLU-04", "WLU-05", "WLU-06", "WLU-07"))
    if "SELF_DESTRUCT" in behaviours:
        status, reason, rules = services["SELF_DESTRUCT"]
        add("behaviour:SELF_DESTRUCT", "SELF DESTRUCT service", status, reason,
            ("src/sim/tactical/session_step_commands.cpp#ability_phase",), rules)
    for behaviour in behaviours & {"DUMMY_DESTROY_AFTER_SPECIAL_WEAPON_FIRED", "BOMB", "PROXIMITY_MINE"}:
        add("behaviour:" + behaviour, behaviour.replace("_", " ") + " service", "unknown",
            "Data opts into this behaviour, but the walks do not establish the complete handler service for this roster. Requires a targeted debug-build read before claiming fidelity.", (), ("UC-03",))
    for locomotor in row["locomotors"]:
        code = "src/units/unit_motion.cpp" if locomotor == "SIMPLE_SPACE_LOCOMOTOR" else ("src/sim/tactical/fighters_motion.cpp" if locomotor == "FIGHTER_LOCOMOTOR" else "src/sim/tactical/fighters_formation.cpp")
        add("locomotor:" + locomotor, locomotor.replace("_", " "), "implemented" if locomotor in {"SIMPLE_SPACE_LOCOMOTOR", "FIGHTER_LOCOMOTOR", "TEAM_LOCOMOTOR"} else "unknown",
            "Movement profiles and simulation service exist; remaining tag-specific gaps are separate needs.", (code,), ("UC-03",))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game-root", default=os.environ.get("EAWR_EAW_GAME_ROOT"))
    parser.add_argument("--output", type=Path, default=ROOT / "data/census/space-units.json")
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--docs", type=Path, help="refresh/check the marked census tables in this Markdown file")
    parser.add_argument("--issues-out", type=Path, help="write uncommitted coordinator issue proposals")
    args = parser.parse_args()
    if not args.game_root:
        if args.check:
            print("SKIPPED: EAWR_EAW_GAME_ROOT is not set")
            return 77
        parser.error("--game-root or EAWR_EAW_GAME_ROOT is required")
    moved = [] if args.check else None  # a check compares first: a moved region does not hide drift (#10173)
    failed = False
    try:
        data = census(args.game_root, moved)
        encoded = encode(data)
        if args.check:
            if not args.output.is_file() or args.output.read_text(encoding="utf-8") != encoded:
                print("Census data/evidence is stale; re-review changed registry/walk evidence, then "
                      "regenerate with EAWR_EAW_GAME_ROOT set: " + REGENERATE, file=sys.stderr)
                failed = True
            else:
                print(f"Census in sync: {len(data['units'])} objects, {len(data['mechanics'])} mechanics")
        else:
            args.output.parent.mkdir(parents=True, exist_ok=True)
            write_text(args.output, encoded)
            print(f"Wrote {len(data['units'])} objects, {len(data['mechanics'])} mechanics")
        if args.docs and not refresh_doc(args.docs, data, args.check):
            print("Census Markdown tables are stale; regenerate with EAWR_EAW_GAME_ROOT set: " +
                  REGENERATE, file=sys.stderr)
            failed = True
        if args.issues_out and not args.check:
            args.issues_out.parent.mkdir(parents=True, exist_ok=True)
            write_text(args.issues_out, proposed_issues(data))
    except (CorpusError, ValueError, ET.ParseError, OSError) as exc:
        print("Census failed: " + str(exc), file=sys.stderr)
        failed = True
    if moved:
        print("Census failed: " + moved_message(moved), file=sys.stderr)
        failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
