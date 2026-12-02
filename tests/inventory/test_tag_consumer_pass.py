"""The consumer pass moves only what the strict rule allows, tags it consumer-auto and is idempotent."""
import copy
import json
from pathlib import Path
import sys
import tempfile
import unittest
import unittest.mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/inventory"))
import tag_consumer_pass as cp


def applied(tag, code, *, basis="reviewed", classes=("SpaceUnit",), types=(), rules=("WX-01",), **extra):
    target = {"code": code, "rules": list(rules), "types": list(types), **extra}
    return {"area": "combat", "basis": basis, "classes": list(classes), "status": "applied", "tag": tag,
            "applied": [target]}


def todo(tag, classes, **extra):
    return {"area": "combat", "basis": "auto", "classes": list(classes), "status": "todo", "tag": tag,
            "note": "Coverage backlog.", "ticket": 6215, **extra}


FAKE_SOURCE = ["auto tag_value = land_model + scale_factor; read(\"Tag_X\"); read(\"Tag_Y\"); read(\"Land_Model_Name\"); read(\"Scale_Factor\");"]


class ConsumerPassTests(unittest.TestCase):
    def setUp(self):
        self.sources = {}
        patcher = unittest.mock.patch.object(cp, "source_lines", lambda path: self.sources.get(path, FAKE_SOURCE))
        patcher.start()
        self.addCleanup(patcher.stop)

    def moved(self, rows):
        moves, excluded = cp.plan(rows)
        return [row["classes"][0] for row, _ in moves], excluded

    def test_strict_rule_moves_a_same_path_todo(self):
        rows = [applied("Scale_Factor", "src/units/a.cpp#scale_factor"), todo("Scale_Factor", ["SpaceUnit"])]
        names, _ = self.moved(rows)
        self.assertEqual(names, ["SpaceUnit"])
        cp.apply_moves(cp.plan(rows)[0])
        row = rows[1]
        self.assertEqual((row["status"], row["basis"]), ("applied", "consumer-auto"))
        self.assertEqual(row["applied"], [{"code": "src/units/a.cpp#scale_factor", "rules": ["WX-01"], "types": []}])
        self.assertEqual((row["tag"], row["classes"], row["area"], row["ticket"]),
                         ("Scale_Factor", ["SpaceUnit"], "combat", 6215))
        self.assertNotIn("Coverage backlog", row["note"])

    def test_different_path_or_reviewed_todo_does_not_move(self):
        rows = [applied("Scale_Factor", "src/units/a.cpp#scale_factor"),
                todo("Abilities/X/Scale_Factor", ["SpaceUnit"]),
                todo("Scale_Factor", ["UniqueUnit"], basis="reviewed"),
                {**todo("Scale_Factor", ["TransportUnit"]), "basis": "consumer-auto"}]
        self.assertEqual(self.moved(rows)[0], [])

    def test_kind_restricted_partial_and_trace_scoped_consumers_do_not_count(self):
        for consumer in (applied("Tag_X", "src/units/a.cpp#tag_value", types=["craft"]),
                         applied("Tag_X", "src/units/a.cpp#tag_value", trace_scope={"object_types": ["A"]}),
                         {**applied("Tag_X", "src/units/a.cpp#tag_value"), "status": "partial"}):
            self.assertEqual(self.moved([consumer, todo("Tag_X", ["SpaceUnit"])])[0], [])

    def test_parse_only_and_land_only_consumers_do_not_count(self):
        for code in ("src/data/xml_registry.cpp#tag_value", "src/units/unit_tables_land.cpp#tag_value"):
            names, excluded = self.moved([applied("Tag_X", code), todo("Tag_X", ["SpaceUnit"])])
            self.assertEqual(names, [])
            self.assertEqual(len(excluded["no-whole-class-consumer"]), 1)

    def test_consumer_moves_only_to_kinds_it_is_cited_for(self):
        # Cited for a space unit: reaches other space units, not a space prop, a marker or a hero.
        rows = [applied("Tag_X", "src/units/a.cpp#tag_value", classes=("UniqueUnit",)), todo("Tag_X", ["TransportUnit"]),
                todo("Tag_X", ["SpaceProp_Obstacle"]), todo("Tag_X", ["Marker"]), todo("Tag_X", ["HeroCompany"])]
        names, excluded = self.moved(rows)
        self.assertEqual(names, ["TransportUnit"])
        self.assertEqual(len(excluded["consumer-does-not-reach-kind"]), 3)

    def test_prop_and_ground_structure_classes_are_one_kind_each(self):
        rows = [applied("Tag_X", "src/units/a.cpp#tag_value", classes=("Props_Story",)), todo("Tag_X", ["Props_Wave"]),
                todo("Tag_X", ["Props_Story"]),
                applied("Tag_Y", "src/units/a.cpp#tag_value", classes=("StarBase",)), todo("Tag_Y", ["SpaceBuildable"])]
        names, _ = self.moved(rows)
        self.assertEqual(names, ["Props_Story"])

    def test_consumer_with_unknown_kind_moves_nothing(self):
        rows = [applied("Tag_X", "src/units/a.cpp#tag_value", classes=("Planet",)), todo("Tag_X", ["SpaceUnit"])]
        self.assertEqual(self.moved(rows)[0], [])

    def test_abstract_and_non_object_classes_get_no_copies(self):
        rows = [applied("Tag_X", "src/units/a.cpp#tag_value", classes=("SpaceUnit", "Template", "Dummy"))]
        rows += [todo("Tag_X", [name]) for name in ("Template", "DummyStructure", "Container", "Dummy", "UnregognizedObject")]
        names, excluded = self.moved(rows)
        self.assertEqual(names, [])
        self.assertEqual(len(excluded["abstract-class"]), 5)
        self.assertIsNone(cp.class_kind("Template"))

    def test_abstract_class_citation_does_not_widen_reach(self):
        rows = [applied("Tag_X", "src/units/a.cpp#tag_value", classes=("Template",)), todo("Tag_X", ["SpaceUnit"])]
        self.assertEqual(self.moved(rows)[0], [])

    def test_land_tags_and_land_classes_are_excluded(self):
        rows = [applied("Land_Model_Name", "src/units/a.cpp#land_model"), todo("Land_Model_Name", ["SpaceUnit"]),
                applied("Tag_X", "src/units/a.cpp#tag_value"), todo("Tag_X", ["GroundInfantry"]),
                todo("Tag_X", ["Ground_Structure_Other"])]
        names, excluded = self.moved(rows)
        self.assertEqual(names, [])
        self.assertEqual(len(excluded["land-tag"]), 1)
        self.assertEqual(len(excluded["land-class"]), 2)

    def test_tactical_class_with_only_auto_resolve_code_is_excluded(self):
        rows = [applied("Tag_X", "src/campaign/auto_resolve_strength.cpp#tag_value", classes=("SpaceUnit", "Marker")),
                todo("Tag_X", ["SpaceUnit"]), todo("Tag_X", ["Marker"])]
        names, excluded = self.moved(rows)
        self.assertEqual(names, ["Marker"])
        self.assertEqual(len(excluded["auto-resolve-only-for-tactical-class"]), 1)

    def test_moved_rows_are_not_consumers_and_a_second_run_finds_nothing(self):
        rows = [applied("Tag_X", "src/units/a.cpp#tag_value"), todo("Tag_X", ["SpaceUnit"]), todo("Tag_X", ["UniqueUnit"])]
        cp.apply_moves(cp.plan(rows)[0])
        self.assertEqual(cp.plan(rows)[0], [])
        before = copy.deepcopy(rows)
        cp.apply_moves(cp.plan(rows)[0])
        self.assertEqual(rows, before)
        # A todo whose only "consumer" is a moved row stays todo.
        rows = [applied("Tag_Y", "src/units/a.cpp#tag_value", basis="consumer-auto"), todo("Tag_Y", ["SpaceUnit"])]
        self.assertEqual(cp.plan(rows)[0], [])

    def test_reviewed_consumers_come_first_and_targets_are_capped(self):
        rows = [applied("Tag_X", f"src/units/f{i}.cpp#tag_value", basis="auto") for i in range(5)]
        rows.append(applied("Tag_X", "src/units/z.cpp#tag_value"))
        rows.append(todo("Tag_X", ["SpaceUnit"]))
        (_row, targets), = cp.plan(rows)[0]
        self.assertEqual(len(targets), cp.MAX_TARGETS)
        self.assertEqual(targets[0]["code"], "src/units/z.cpp#tag_value")

    def test_sample_is_seeded_and_reproducible(self):
        rows = [applied("Tag_X", "src/units/a.cpp#tag_value", classes=("Marker",))] + [todo("Tag_X", [f"Marker_{i:02d}"]) for i in range(40)]
        cp.apply_moves(cp.plan(rows)[0])
        first = [r["classes"][0] for r in cp.sample_rows(rows, 30, 7)]
        self.assertEqual(first, [r["classes"][0] for r in cp.sample_rows(list(reversed(rows)), 30, 7)])
        self.assertEqual(len(set(first)), 30)
        self.assertNotEqual(first, [r["classes"][0] for r in cp.sample_rows(rows, 30, 8)])

    def test_consumer_file_must_read_the_tag_literally(self):
        rows = [applied("Tag_X", "src/units/a.cpp#tag_value"), todo("Tag_X", ["TransportUnit"])]
        self.sources["src/units/a.cpp"] = ["int tag_value = unit.speed;  // \"Tag_X\" is documented here", "/* \"Tag_X\" */"]
        names, excluded = self.moved(rows)
        self.assertEqual(names, [])
        self.assertEqual(len(excluded["no-whole-class-consumer"]), 1)
        self.sources["src/units/a.cpp"] = ["int tag_value = unit.speed;", "float v = unit.tag_x;"]
        self.assertEqual(self.moved(rows)[0], [])  # a snake_case member is not a literal read
        self.sources["src/units/a.cpp"] = ["int tag_value = unit.speed;", 'float v = number(node, "tag_x");']
        self.assertEqual(self.moved(rows)[0], ["TransportUnit"])
        self.assertEqual(cp.literal_read_line("Tag_X", "src/units/a.cpp#tag_value"), 2)
        # The read has to sit in the block of the cited anchor, not elsewhere in the file.
        self.sources["src/units/a.cpp"] = ["void other() {", '  read("Tag_X");', "}", "void tag_value() {", "  return;", "}"]
        self.assertIsNone(cp.literal_read_line("Tag_X", "src/units/a.cpp#tag_value"))
        self.assertEqual(cp.literal_read_line("Tag_X", "src/units/a.cpp#other"), 2)
        self.assertIsNone(cp.literal_read_line("Tag_X", "src/units/a.cpp#missing_anchor"))

    def test_literal_match_is_a_whole_identifier_and_uses_the_leaf_or_attribute_parent(self):
        self.assertIsNone(cp.literal_pattern("Tag_X").search('tag_xy = 1; "Tag_XY"; "my_Tag_X"; Tag_X'))
        self.assertTrue(cp.literal_pattern("A/B/Scale_Factor").search('value("Scale_Factor")'))
        self.assertTrue(cp.literal_pattern("A/B/Scale_Factor").search('path("A/B/Scale_Factor")'))
        self.assertEqual(cp.tag_leaf("Abilities/Redirect_Blaster_Ability/@Name"), "Redirect_Blaster_Ability")
        self.assertEqual(cp.tag_leaf("Abilities/X/Recharge_Seconds"), "Recharge_Seconds")

    def test_tag_name_used_only_as_a_scaling_label_is_not_a_read(self):
        self.sources["src/units/a.cpp"] = ['int tag_value = scaled(raw, id, "Tag_X");', 'auto r = times(v, "Tag_X");']
        self.assertIsNone(cp.literal_read_line("Tag_X", "src/units/a.cpp#tag_value"))
        self.sources["src/units/a.cpp"] = ['int tag_value = scaled(raw, id, "Tag_X");', 'auto r = number(node, "Tag_X");']
        self.assertEqual(cp.literal_read_line("Tag_X", "src/units/a.cpp#tag_value"), 2)

    def test_label_only_files_and_cost_conditional_curves_do_not_count(self):
        for tag, path in (("Custom_Hard_XExtent", "src/units/unit_motion.cpp"),
                          ("Cost_Mod_By_Base_Level", "src/campaign/live_setup.cpp")):
            self.sources[path] = [f'auto x = 1; read("{tag}");']
            self.assertEqual(self.moved([applied(tag, f"{path}#x"), todo(tag, ["SpaceUnit"])])[0], [], tag)

    def test_missing_consumer_file_does_not_count(self):
        self.sources["src/units/a.cpp"] = []
        self.assertEqual(self.moved([applied("Tag_X", "src/units/a.cpp#tag_value"), todo("Tag_X", ["SpaceUnit"])])[0], [])

    def test_breakoff_and_cost_conditional_readers_do_not_count(self):
        for tag, path in (("Death_Explosions", "apps/viewer/src/debris_props.cpp"),
                          ("Is_Discardable", "src/skirmish/start.cpp"),
                          ("Can_Be_Neutralized_By_Minor_Heroes", "src/sim/galactic/ability_neutralize.cpp")):
            self.sources[path] = [f'auto x = 1; read("{tag}");']
            self.assertEqual(self.moved([applied(tag, f"{path}#x"), todo(tag, ["SpaceUnit"])])[0], [], tag)

    def test_cli_dry_run_writes_nothing_and_apply_writes_shards(self):
        with tempfile.TemporaryDirectory() as temporary:
            shard = {"schema_version": 2, "evidence": {}, "rows": sorted(
                [applied("Tag_X", "src/units/a.cpp#tag_value"), todo("Tag_X", ["SpaceUnit"])],
                key=lambda r: r["classes"][0])}
            path = Path(temporary) / "statuses.json"
            text = json.dumps(shard)
            path.write_text(text, encoding="utf-8")
            self.assertEqual(cp.main(["--statuses", str(path), "--dry-run"]), 0)
            self.assertEqual(path.read_text(encoding="utf-8"), text)
            self.assertEqual(cp.main(["--statuses", str(path)]), 0)
            rows = json.loads(path.read_text(encoding="utf-8"))["rows"]
            self.assertEqual(sorted(r["basis"] for r in rows), ["consumer-auto", "reviewed"])


if __name__ == "__main__":
    unittest.main()
