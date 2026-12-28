"""Stock-free checks for the GC inventory's evidence and uncertainty rules."""
import hashlib
import json
from pathlib import Path
import tempfile
import unittest
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.inventory.galactic_lua_api import generate, dependencies


class GalacticInventoryTests(unittest.TestCase):
    def fixture(self, sources):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name)
        rows = []
        for path, text in sources.items():
            data = text.encode()
            target = root / path
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
            rows.append({"logical_path": path, "sha256": hashlib.sha256(data).hexdigest(), "source_id": "fixture"})
        return root, {"manifest_id": "fixture", "profiles": [{"profile": "foc", "file_outcomes": rows}]}

    def test_closure_scopes_helpers_and_reports_unknown_calls(self):
        root, manifest = self.fixture({
            "data/scripts/story/a.lua": 'require("Shared")\nfunction OnlyA() end\nFind_Player("x")\n',
            "data/scripts/story/b.lua": 'require("Shared")\nOnlyA()\n',
            "data/scripts/library/shared.lua": 'function SharedHelper() end\nGetCurrentTime()\n',
            "data/scripts/ai/spacemode/unrelated.lua": 'function OnlyA() end\n',
        })
        registrations = {"entries": [{"exposed_name": "Find_Player", "call_kind": "global"}]}
        result = generate(root, manifest, registrations)
        rows = {row["symbol"]: row for row in result["rows"]}
        self.assertEqual(result["counts"]["scripts"], 3)
        self.assertEqual(rows["Find_Player"]["status"], "missing")
        self.assertEqual(rows["GetCurrentTime"]["status"], "bound")
        self.assertEqual(rows["OnlyA"]["status"], "unresolved")
        self.assertNotIn(str(root), json.dumps(result))
        self.assertEqual(result, generate(root, manifest, registrations))

    def test_findplanet_is_partial_in_story_host(self):
        root, manifest = self.fixture({"data/scripts/story/a.lua": 'FindPlanet("x")'})
        registrations = {"entries": [{"exposed_name": "FindPlanet", "call_kind": "global"}]}
        row = generate(root, manifest, registrations)["rows"][0]
        self.assertEqual((row["status"], row["target"]), ("partial", "src/campaign/galactic_story_scripts.cpp"))

    def test_difficulty_is_partial_only_for_the_player_receiver(self):
        root, manifest = self.fixture({"data/scripts/story/a.lua":
            'PlayerObject.Get_Difficulty()\nObject.Get_Difficulty()\nowner.Get_Difficulty()'})
        registrations = {"entries": [{"exposed_name": "Get_Difficulty", "call_kind": "member"}]}
        rows = generate(root, manifest, registrations)["rows"]
        partial = [row for row in rows if row["status"] == "partial"]
        missing = [row for row in rows if row["status"] == "missing"]
        self.assertEqual(len(partial), 1)
        self.assertEqual(partial[0]["receiver_expressions"], ["PlayerObject.Get_Difficulty"])
        self.assertEqual(len(missing), 1)
        self.assertEqual(missing[0]["receiver_expressions"], ["Object.Get_Difficulty", "owner.Get_Difficulty"])

    def test_shared_global_values_are_partial_only_for_the_global_receiver(self):
        root, manifest = self.fixture({"data/scripts/story/a.lua":
            'GlobalValue.Set("key", "value")\nGlobalValue.Get("key")\nThreadValue.Get("key")\nother.Get("key")'})
        registrations = {"entries": [{"exposed_name": "Get", "call_kind": "member"},
                                     {"exposed_name": "Set", "call_kind": "member"}]}
        rows = generate(root, manifest, registrations)["rows"]
        partial = [row for row in rows if row["status"] == "partial"]
        self.assertEqual(len(partial), 2)
        self.assertEqual({row["target"] for row in partial}, {"src/script/authoritative/bindings.cpp"})
        self.assertEqual([row["symbol"] for row in rows if row["status"] == "bound"], ["ThreadValue.Get"])
        self.assertEqual([row["receiver_expressions"] for row in rows if row["status"] == "missing"], [["other.Get"]])

    def test_pinned_winning_bytes_are_required(self):
        root, manifest = self.fixture({"data/scripts/story/a.lua": 'Find_Player("x")'})
        (root / "data/scripts/story/a.lua").write_text("changed")
        with self.assertRaisesRegex(ValueError, "differs from the committed manifest"):
            generate(root, manifest, {"entries": []})

    def test_ai_raid_and_corruption_adapters_are_partial_not_missing(self):
        root, manifest = self.fixture({"data/scripts/ai/galacticmode/raid.lua":
            'force.Is_Raid_Capable()\nforce.Raid(target)\nWaitForStarbase(planet, 2)\nplanet.Is_Corrupted()\nRaid()\nplanet.WaitForStarbase()'})
        registrations = {"entries": [
            {"exposed_name": name, "call_kind": "member"}
            for name in ("Is_Raid_Capable", "Raid", "Is_Corrupted")
        ] + [{"exposed_name": "WaitForStarbase", "call_kind": "global"}]}
        rows = {(row["symbol"], row["call_kind"]): row for row in generate(root, manifest, registrations)["rows"]}
        for symbol, kind in (("Is_Raid_Capable", "member"), ("Raid", "member"),
                             ("WaitForStarbase", "global"), ("Is_Corrupted", "member")):
            self.assertEqual(rows[symbol, kind]["status"], "partial")
            self.assertTrue(rows[symbol, kind]["target"].startswith("src/script/foc/"))
        self.assertEqual(rows["Raid", "global"]["status"], "unresolved")
        self.assertEqual(rows["WaitForStarbase", "member"]["status"], "unresolved")

    def test_unsynchronized_random_is_forbidden_not_an_adapter_gap(self):
        root, manifest = self.fixture({"data/scripts/story/a.lua": 'GameRandom.Free_Random(1, 2)'})
        registrations = {"entries": [{"exposed_name": "Free_Random", "call_kind": "member"}]}
        result = generate(root, manifest, registrations)
        self.assertEqual(result["rows"][0]["status"], "forbidden")
        self.assertEqual(result["rows"][0]["target"], "docs/lua-sandbox.md")

    def test_dynamic_calls_and_ambiguous_require_stay_visible(self):
        root, manifest = self.fixture({
            "data/scripts/story/a.lua": 'require("Duplicate")\nlocal f = {}; f[1]()\n',
            "data/scripts/library/duplicate.lua": '',
            "data/scripts/ai/spacemode/duplicate.lua": '',
        })
        result = generate(root, manifest, {"entries": []})
        self.assertTrue(any("ambiguous" in row["reason"] for row in result["unresolved"]))
        self.assertTrue(any("call" in row["reason"] for row in result["unresolved"]))
        self.assertEqual(result["counts"]["scripts"], 1)

    def test_require_lexing_ignores_comments_and_preserves_dynamic_edges(self):
        modules, dynamic = dependencies(b'-- require("Wrong")\nrequire [[Right]]\nrequire(variable)\nrequire("prefix" .. variable)')
        self.assertEqual(modules, {"right"})
        self.assertEqual(dynamic, [3, 4])


if __name__ == "__main__":
    unittest.main()
