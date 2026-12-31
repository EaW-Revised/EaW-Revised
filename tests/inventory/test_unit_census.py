"""Census contracts: repeated lists, variant winners and unsupported handlers."""
from __future__ import annotations

import contextlib
import io
import json
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.inventory import unit_census as census


def catalog(*definitions):
    result = census.Catalog.__new__(census.Catalog)
    result.defs = {}
    result.cache = {}
    result.duplicates = []
    for index, raw in enumerate(definitions):
        result.add(ET.fromstring(raw), "data/xml/fixture.xml", "base", 0, index)
    return result


class UnitCensusTests(unittest.TestCase):
    def test_garrison_upgrade_reaches_squadrons_and_their_craft(self):
        c = catalog('<SpaceUnit Name="Upgrade"><Abilities><Garrison_Upgrade_Ability>'
                    '<Activation_Style>Space_Automatic</Activation_Style>'
                    '<Additional_Garrison_Units>alpha, Beta ALPHA</Additional_Garrison_Units>'
                    '</Garrison_Upgrade_Ability></Abilities></SpaceUnit>',
                    '<Squadron Name="Alpha"><Squadron_Units>Scout</Squadron_Units></Squadron>',
                    '<Squadron Name="Beta"/>', '<SpaceUnit Name="Scout"/>')
        upgrade = c.resolve("Upgrade")
        edges = census.dependencies(c, upgrade, *census.abilities(upgrade))
        self.assertEqual([(edge["object"], edge["relation"], edge["tag"]) for edge in edges],
                         [(name, "ability_spawn", "Additional_Garrison_Units")
                          for name in ("Alpha", "Alpha", "Beta")])
        squadron = c.resolve(edges[0]["object"])
        self.assertEqual(census.dependencies(c, squadron, *census.abilities(squadron))[0]["object"], "Scout")

    def test_variant_closest_layer_preserves_repeated_lists(self):
        c = catalog('<SpaceUnit Name="base"><HardPoints>old</HardPoints><Max_Speed>1</Max_Speed></SpaceUnit>',
                    '<SpaceUnit Name="child"><Variant_Of_Existing_Type>base</Variant_Of_Existing_Type>'
                    '<HardPoints>a</HardPoints><HardPoints>b</HardPoints><Max_Speed>2</Max_Speed>'
                    '<Max_Speed>3</Max_Speed></SpaceUnit>')
        obj = c.resolve("CHILD")
        self.assertEqual([census.text(n) for n, _, _ in obj["values"]["hardpoints"]], ["a", "b"])
        self.assertEqual(census.value(obj, "Max_Speed"), "3")
        self.assertEqual(obj["variant_chain"], ["child", "base"])

    def test_variant_cycle_fails_instead_of_losing_reachable_units(self):
        c = catalog('<SpaceUnit Name="a"><Variant_Of_Existing_Type>b</Variant_Of_Existing_Type></SpaceUnit>',
                    '<SpaceUnit Name="b"><Variant_Of_Existing_Type>a</Variant_Of_Existing_Type></SpaceUnit>')
        with self.assertRaisesRegex(ValueError, "variant cycle"):
            c.resolve("a")

    def test_stronger_layer_wins_over_later_registry_order(self):
        c = catalog('<SpaceUnit Name="unit"><Max_Speed>1</Max_Speed></SpaceUnit>')
        c.add(ET.fromstring('<SpaceUnit Name="unit"><Max_Speed>2</Max_Speed></SpaceUnit>'),
              "data/xml/expansion.xml", "expansion", 0, 0)
        c.add(ET.fromstring('<SpaceUnit Name="unit"><Max_Speed>3</Max_Speed></SpaceUnit>'),
              "data/xml/base.xml", "base", 10, 10)
        self.assertEqual(census.value(c.resolve("unit"), "Max_Speed"), "2")

    def test_hero_candidates_keep_disagreement_and_exclude_ground_abilities(self):
        c = catalog('<HeroCompany Name="purchase"><Company_Units>hero</Company_Units>'
                    '<Company_Transport_Unit>transport</Company_Transport_Unit><Unit_Abilities_Data>'
                    '<Unit_Ability><Type>SPRINT</Type></Unit_Ability></Unit_Abilities_Data></HeroCompany>',
                    '<UniqueUnit Name="hero"><Unique_Space_Unit>fighter</Unique_Space_Unit></UniqueUnit>',
                    '<SpaceUnit Name="transport"/>', '<SpaceUnit Name="fighter"/>')
        obj = c.resolve("purchase")
        unit, special = census.abilities(obj)
        self.assertEqual(unit, [])
        edges = census.dependencies(c, obj, unit, special)
        self.assertEqual({e["object"] for e in edges}, {"transport", "fighter"})
        self.assertEqual({e["relation"] for e in edges}, {"hero_deployment_candidate"})

    def test_craft_multiplicity_and_inactive_carrier_lists(self):
        c = catalog('<Squadron Name="s"><Squadron_Units>a,a</Squadron_Units>'
                    '<Squadron_Units>a</Squadron_Units><Starting_Spawned_Units_Tech_0>a,2</Starting_Spawned_Units_Tech_0></Squadron>',
                    '<SpaceUnit Name="a"/>')
        edges = census.dependencies(c, c.resolve("s"), [], [])
        self.assertEqual(len(edges), 1)
        self.assertEqual(edges[0]["count"], "3")

    def test_missing_spawn_reference_fails(self):
        c = catalog('<SpaceUnit Name="unit"><Spawned_Object_Type>missing</Spawned_Object_Type></SpaceUnit>')
        with self.assertRaisesRegex(ValueError, "missing spawned"):
            census.dependencies(c, c.resolve("unit"), [], [])

    def test_charged_hardpoint_inherits_special_profile_and_follows_downstream(self):
        c = catalog('<SpaceUnit Name="ship"><HardPoints>derived_hp</HardPoints></SpaceUnit>',
                    '<HardPoint Name="base_hp"><Fire_Projectile_Type>ordinary</Fire_Projectile_Type>'
                    '<Blast_Ability_Fire_Projectile_Type>charged</Blast_Ability_Fire_Projectile_Type></HardPoint>',
                    '<HardPoint Name="derived_hp"><Variant_Of_Existing_Type>base_hp</Variant_Of_Existing_Type></HardPoint>',
                    '<Projectile Name="ordinary"><Projectile_Damage>10</Projectile_Damage></Projectile>',
                    '<Projectile Name="charged"><Projectile_Damage>600</Projectile_Damage>'
                    '<Projectile_Blast_Area_Damage>400</Projectile_Blast_Area_Damage>'
                    '<Projectile_Blast_Area_Range>250</Projectile_Blast_Area_Range>'
                    '<Spawned_Object_Type>effect</Spawned_Object_Type></Projectile>',
                    '<Projectile Name="effect"><Projectile_Damage>20</Projectile_Damage></Projectile>')
        weapons = census.weapon(c, c.resolve("ship"))
        profiles = {p["id"]: p for p in weapons["projectiles"]}
        self.assertEqual(set(profiles), {"ordinary", "charged", "effect"})
        self.assertEqual(weapons["hardpoints"][0]["projectile"], "ordinary")
        fields = {r["tag"]: r["value"] for r in profiles["charged"]["fields"]}
        self.assertEqual(fields["Projectile_Damage"], "600")
        self.assertEqual(fields["Projectile_Blast_Area_Damage"], "400")
        self.assertEqual(fields["Projectile_Blast_Area_Range"], "250")

    def test_missing_charged_projectile_fails(self):
        c = catalog('<SpaceUnit Name="ship"><HardPoints>hp</HardPoints></SpaceUnit>',
                    '<HardPoint Name="hp"><Blast_Ability_Fire_Projectile_Type>missing</Blast_Ability_Fire_Projectile_Type></HardPoint>')
        with self.assertRaisesRegex(ValueError, "unresolved object: missing"):
            census.weapon(c, c.resolve("ship"))

    def test_unsupported_ability_never_claims_implemented(self):
        row = {"id": "unit", "class": "SpaceUnit", "category": [], "acquisition": [], "behaviours": [],
               "locomotors": [], "unit_abilities": [{"type": "UNSUPPORTED_TEST_ABILITY", "fields": {}}], "special_abilities": []}
        statuses = []
        def mechanic(key, title, status, *args):
            statuses.append(status)
            return key
        census.handler_needs(row, mechanic, lambda *args: None)
        self.assertEqual(statuses, ["missing"])

    def test_hero_damage_modes_require_a_fully_supported_profile(self):
        for kind, modifier in (("INVULNERABILITY", "TAKE_DAMAGE_MULTIPLIER, 0"),
                               ("POWER_TO_WEAPONS", "CAUSE_DAMAGE_MULTIPLIER, 2.5")):
            for unknown in (False, True):
                fields = {"Mod_Multiplier": [modifier] + (["UNKNOWN_MULTIPLIER, 2"] if unknown else [])}
                row = {"id": "unit", "class": "SpaceUnit", "category": [], "acquisition": [], "behaviours": [],
                       "locomotors": [], "unit_abilities": [{"type": kind, "fields": fields}], "special_abilities": []}
                statuses = {}
                def mechanic(key, title, status, *args):
                    statuses[key] = status
                    return key
                census.handler_needs(row, mechanic, lambda *args: None)
                self.assertEqual(statuses["unit-ability:" + kind], "implemented")
                if unknown:
                    self.assertNotIn("ability-damage-modifiers", statuses)
                    self.assertEqual(statuses["ability-other-modifiers"], "partial")
                else:
                    self.assertEqual(statuses["ability-damage-modifiers"], "implemented")
                    self.assertNotIn("ability-other-modifiers", statuses)

    def test_blast_evidence_is_peacebringer_scoped_and_keeps_deferred_policies(self):
        for name, status in (("The_Peacebringer", "partial"), ("Other_Carrier", "missing")):
            row = {"id": name, "class": "UniqueUnit", "category": [], "acquisition": [],
                   "behaviours": [], "locomotors": [],
                   "special_abilities": [{"handler": "Blast_Ability", "fields": {"Activation_Style": ["User_Input"]}}],
                   "unit_abilities": [{"type": "BLAST", "fields": {}}]}
            evidence = {}
            def mechanic(key, title, current, reason, code=(), rules=(), *args):
                evidence[key] = (current, reason, rules)
                return key
            census.handler_needs(row, mechanic, lambda *args: None)
            self.assertEqual(evidence["unit-ability:BLAST"][0], status)
            self.assertEqual(evidence["special-handler:Blast_Ability"][0], status)
            if name == "The_Peacebringer":
                self.assertIn("WAD-36", evidence["unit-ability:BLAST"][2])
                self.assertIn("FD-56", evidence["unit-ability:BLAST"][1])
                self.assertIn("UFS-30", evidence["special-handler:Blast_Ability"][1])

    def test_lure_census_cites_service_and_preserves_presentation_limits(self):
        row = {"id": "A-Wing", "class": "SpaceUnit", "category": [], "acquisition": [],
               "behaviours": ["LURE"], "locomotors": [], "special_abilities": [],
               "unit_abilities": [{"type": "LURE", "fields": {"Mod_Multiplier": ["TAKE_DAMAGE_MULTIPLIER, 0.7"]}}]}
        evidence = {}
        def mechanic(key, title, status, reason, code=(), rules=(), *args):
            evidence[key] = (status, reason, rules)
            return key
        census.handler_needs(row, mechanic, lambda *args: None)
        self.assertEqual(evidence["unit-ability:LURE"][0], "partial")
        self.assertIn("WLU-09", evidence["unit-ability:LURE"][2])
        self.assertIn("retail comparison is pending", evidence["unit-ability:LURE"][1])
        self.assertEqual(evidence["behaviour:LURE"][0], "implemented")
        self.assertIn("WLU-06", evidence["behaviour:LURE"][2])
        self.assertEqual(evidence["ability-damage-modifiers"][0], "implemented")

    def test_upgrade_admission_preserves_deferred_effects(self):
        def statuses(handler, fields, cls="UpgradeObject", collision=True):
            row = {"id": "upgrade", "class": cls, "category": [], "acquisition": [{"route": "station_menu", "level": 3}],
                   "behaviours": [], "locomotors": [], "unit_abilities": [], "catalog_namespace_collision": collision,
                   "special_abilities": [{"handler": handler, "fields": fields}]}
            result = {}
            def mechanic(key, title, status, *args):
                result[key] = status
                return key
            admitted = {}
            census.handler_needs(row, mechanic, lambda row, key, status: admitted.update({key: status}))
            self.assertEqual(admitted, result)
            self.assertEqual(result["station-unlocks"], "implemented")
            if collision:
                self.assertEqual(result["catalog-ability-name-collision"], "implemented")
            return result["special-handler:" + handler]
        self.assertEqual(statuses("Combat_Bonus_Ability", {"Activation_Style": ["Space_Automatic"],
            "Movement_Speed_Bonus_Percentage": ["0.25"]}), "implemented")
        self.assertEqual(statuses("Combat_Bonus_Ability", {"Activation_Style": ["Space_Automatic"],
            "Fire_Range_Bonus_Percentage": [".15"]}), "implemented")
        self.assertEqual(statuses("Starbase_Upgrade_Ability", {"Activation_Style": ["Skirmish_Automatic"]}), "implemented")
        self.assertEqual(statuses("Income_Stream_Mod_Ability", {"Income_Multiplier": ["1.25"]}), "missing")
        self.assertEqual(statuses("Income_Stream_Mod_Ability", {"Income_Multiplier": ["1.2"],
            "Target_Stream_Source": ["Empire_Mineral_Extractor"]}), "implemented")
        self.assertEqual(statuses("Income_Stream_Mod_Ability", {"Income_Multiplier": ["1.4"],
            "Target_Stream_Source": ["Rebel_Mineral_Extractor"], "Unknown_Modifier_Field": ["1"]}), "partial")
        self.assertEqual(statuses("Income_Stream_Mod_Ability", {"Income_Multiplier": ["1.2"],
            "Target_Stream_Source": ["unloaded_source"]}), "missing")
        self.assertEqual(statuses("Income_Stream_Mod_Ability", {"Income_Multiplier": ["1.2"],
            "Target_Stream_Source": ["Empire_Mineral_Extractor"]}, cls="StarBase", collision=False), "missing")
        self.assertEqual(statuses("Battlefield_Modifier_Ability", {}), "missing")
        self.assertEqual(statuses("Force_Healing_Ability", {"Activation_Style": ["Space_Automatic"]},
            cls="SpaceBuildable", collision=False), "partial")
        self.assertEqual(statuses("Force_Healing_Ability", {"Activation_Style": ["Skirmish_Automatic"]},
            cls="SpaceBuildable", collision=False), "partial")
        self.assertEqual(statuses("Force_Healing_Ability", {}, cls="SpaceBuildable", collision=False), "missing")
        self.assertEqual(statuses("Combat_Bonus_Ability", {"Activation_Style": ["Space_Automatic"]},
            cls="UniqueUnit", collision=False), "partial")

    def test_underworld_ground_modifier_is_outside_the_space_census(self):
        ability = {"handler": "Income_Stream_Mod_Ability",
                   "fields": {"Target_Stream_Source": ["Skirmish_Ground_Mining_Facility_U"]}}
        row = {"id": "UL_Extort_Cash_L1_Upgrade", "class": "UpgradeObject", "category": [],
               "acquisition": [], "behaviours": [], "locomotors": [], "unit_abilities": [],
               "special_abilities": [ability]}
        outcomes = {}
        def mechanic(key, title, status, *args):
            outcomes[key] = status
            return key
        census.handler_needs(row, mechanic, lambda *args: None)
        self.assertEqual(ability["scope"], "land-or-galactic")
        self.assertNotIn("special-handler:Income_Stream_Mod_Ability", outcomes)

    def test_land_and_galactic_walks_are_not_space_evidence(self):
        from tools.inventory import census_review
        line = "| {0}-1 | `Shared_Tag` row citing WCC-25 (legacy #900). |\n| G-1 | gap (legacy #901) |\n"
        with tempfile.TemporaryDirectory() as directory:
            walks = Path(directory) / "docs/behaviour/walks"
            walks.mkdir(parents=True)
            (walks / "capital-combat.md").write_text(line.format("WCC"), encoding="utf-8")
            (walks / "land-combat.md").write_text(line.format("LC").replace("Shared_Tag", "Land_Tag"),
                                                  encoding="utf-8")
            (walks / "gc-tactical.md").write_text(line.format("WGT").replace("Shared_Tag", "Gc_Tag"),
                                                  encoding="utf-8")
            with mock.patch.object(census_review, "ROOT", Path(directory)):
                rules, tickets, gaps, tag_rules = census_review.rule_index()
        self.assertEqual(tag_rules["shared_tag"], {"WCC-1", "WCC-25"})
        self.assertNotIn("land_tag", tag_rules)
        self.assertNotIn("gc_tag", tag_rules)
        self.assertEqual([gap["source"] for gap in gaps[901]], ["docs/behaviour/walks/capital-combat.md"])
        self.assertIn("WGT-1", rules)

    def test_region_fingerprint_ignores_unrelated_edits_but_detects_handler_edits(self):
        region = {"start": "void reviewed() {", "end": "void unrelated() {"}
        source = 'void reviewed() { const char* brace = "}"; }\nvoid unrelated() {}\n'
        digest = census.region_digest(source, region)
        self.assertEqual(census.region_digest("// new header\n" + source + "// new footer\n", region), digest)
        self.assertEqual(census.region_digest(source.replace("\n", "\r\n"), region), digest)
        self.assertNotEqual(census.region_digest(source.replace('"}"', '"{"'), region), digest)
        for invalid in (source.replace("reviewed", "renamed"), source + source,
                        'void unrelated() {}\nvoid reviewed() {}\n'):
            with self.assertRaises(ValueError):
                census.region_digest(invalid, region)

    def test_check_reports_drift_and_moved_regions_together(self):
        names = [f"Skirmish_{faction}_Star_Base_{level}" for faction in census.FACTIONS for level in range(1, 6)]
        fixture = catalog(*(f'<SpaceUnit Name="{name}"/>' for name in [*names, *census.PADS, *census.FACTIONS]))
        fixture.nested, fixture.hashes = {}, {}
        with tempfile.TemporaryDirectory() as directory, \
             mock.patch.object(census, "Catalog", return_value=fixture):
            with mock.patch.object(census, "changed_fingerprints", return_value=[]):
                snapshot = census.encode(census.census("unused"))
            output = Path(directory) / "snapshot.json"
            def check(content, moved):
                output.write_text(content, encoding="utf-8")
                with mock.patch.object(census, "changed_fingerprints", return_value=moved), \
                     mock.patch.object(sys, "argv", ["unit_census.py", "--game-root", "unused", "--check",
                                                     "--output", str(output)]), \
                     contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as error:
                    code = census.main()
                self.assertEqual(output.read_text(encoding="utf-8"), content)
                return code, "data/evidence is stale" in error.getvalue(), "source.cpp#moved" in error.getvalue()
            self.assertEqual(check(snapshot, []), (0, False, False))
            self.assertEqual(check("{}", []), (1, True, False))
            self.assertEqual(check(snapshot, ["source.cpp#moved"]), (1, False, True))
            self.assertEqual(check("{}", ["source.cpp#moved"]), (1, True, True))

    def test_stale_review_names_regions_and_refuses_to_overwrite_snapshot(self):
        moved = ["src/units/unit_tables.cpp#load_abilities", "src/sim/tactical/session_step_commands.cpp#apply_ability"]
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "snapshot.json"
            output.write_text("reviewed snapshot", encoding="utf-8")
            with mock.patch.object(census, "changed_fingerprints", return_value=moved), \
                 mock.patch.object(census, "Catalog") as assets, \
                 mock.patch.object(sys, "argv", ["unit_census.py", "--game-root", "unused", "--output", str(output)]), \
                 mock.patch.object(sys, "stderr") as error:
                self.assertEqual(census.main(), 1)
                message = error.write.call_args_list[0].args[0]
                for name in moved:
                    self.assertIn(name, message)
                self.assertIn(census.REGENERATE, message)
                assets.assert_not_called()
            self.assertEqual(output.read_text(encoding="utf-8"), "reviewed snapshot")

    def test_display_ids_stay_with_their_mechanic(self):
        committed = census.committed_display_ids(ROOT / "data/census/space-units.json")
        kept, retired = census.stable_display_ids(committed, committed)
        self.assertEqual((kept, retired), (committed, {}))
        # A mechanic that sorts first is appended; no other number moves.
        last = max(int(display_id[1:]) for display_id in committed.values())
        grown, _ = census.stable_display_ids({*committed, "a-new-mechanic"}, committed)
        self.assertEqual(grown, {**committed, "a-new-mechanic": f"M{last + 1:03}"})

    def test_retired_display_ids_are_not_reused(self):
        committed = {"a": "M001", "b": "M002", "c": "M003"}
        current, retired = census.stable_display_ids({"a", "b"}, committed)
        self.assertEqual((current, retired), ({"a": "M001", "b": "M002"}, {"c": "M003"}))
        self.assertEqual(census.stable_display_ids({"a", "b", "d"}, {**current, **retired}),
                         ({"a": "M001", "b": "M002", "d": "M004"}, {"c": "M003"}))
        self.assertEqual(census.stable_display_ids({"a", "b", "c"}, {**current, **retired}), (committed, {}))

    def test_merged_duplicate_display_id_is_resolved(self):
        committed = {"a": "M001", "y": "M002", "x": "M002", "gone": "M002"}
        current, retired = census.stable_display_ids({"a", "x", "y"}, committed)
        self.assertEqual((current, retired), ({"a": "M001", "x": "M002", "y": "M003"}, {}))
        self.assertEqual(census.stable_display_ids({"a", "x", "y"}, current), (current, {}))

    def test_census_takes_display_ids_from_the_checked_in_snapshot(self):
        roots = [f"Skirmish_{faction}_Star_Base_{level}" for faction in census.FACTIONS for level in range(1, 6)]
        names = [*roots, *census.PADS, *census.FACTIONS]
        def refresh(directory, *tags):
            body = "".join(f"<{tag}>1</{tag}>" for tag in tags)
            fixture = catalog(*(f'<SpaceUnit Name="{name}">{body if name == roots[0] else ""}</SpaceUnit>' for name in names))
            fixture.nested, fixture.hashes = {}, {}
            with mock.patch.object(census, "ROOT", Path(directory)), \
                 mock.patch.object(census, "changed_fingerprints", return_value=[]), \
                 mock.patch.object(census, "load_registry", return_value={"rows": []}), \
                 mock.patch.object(census, "rule_index", return_value=({}, {}, {}, {})), \
                 mock.patch.object(census, "Catalog", return_value=fixture):
                data = census.census("unused")
            snapshot.write_text(census.encode(data), encoding="utf-8")
            return {m["id"].rsplit("/")[-1]: m["display_id"] for m in data["mechanics"]
                    if m["id"].startswith("unregistered:")}, data
        with tempfile.TemporaryDirectory() as directory:
            snapshot = Path(directory) / "data/census/space-units.json"
            snapshot.parent.mkdir(parents=True)
            (snapshot.parent / "mechanic-review.json").write_text("{}", encoding="utf-8")
            # The fixture stations always need two dispatch mechanics, which take M001 and M002.
            ids, data = refresh(directory, "Max_Speed", "Weapon_Delay")
            self.assertEqual(ids, {"max_speed": "M003", "weapon_delay": "M004"})
            self.assertNotIn("retired_mechanics", data)
            ids, _ = refresh(directory, "Damage", "Max_Speed", "Weapon_Delay")
            self.assertEqual(ids, {"damage": "M005", "max_speed": "M003", "weapon_delay": "M004"})
            ids, data = refresh(directory, "Max_Speed", "Weapon_Delay")
            self.assertEqual(list(data["retired_mechanics"].values()), ["M005"])
            ids, _ = refresh(directory, "Energy_Capacity", "Max_Speed", "Weapon_Delay")
            self.assertEqual(ids["energy_capacity"], "M006")
            snapshot.write_text("<<<<<<< ours\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "take either side"):
                refresh(directory, "Max_Speed")

    def test_record_encoding_is_valid_and_deterministic(self):
        data = {"units": [{"id": "a", "nested": {"b": [1, 2]}}],
                "weapon_definitions": {"hardpoints": {}, "projectiles": {}}}
        self.assertEqual(json.loads(census.encode(data)), data)
        self.assertEqual(census.encode(data), census.encode(data))


if __name__ == "__main__":
    unittest.main()
