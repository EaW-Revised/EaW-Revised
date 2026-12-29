"""Every sound tag of the data names what starts it in a space and in a land battle (docs/tag-coverage.md, sound routes)."""

import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "inventory"))

import sound_routes  # noqa: E402

SOURCE = '''
void BattleAudio::frame(const View& live) {
    if (options_.land) {
        land_pass(live); // not space_pass(live)
    } else space_pass(live);
    if (!live.options().land) play(cue, "space_only");
    if (options_.land && held) play(cue, "land_when_held");
    shared(live);
}

void BattleAudio::space_pass(const View& live) {
    toggle(live);
    if (reason == "land_death") return;
}

void BattleAudio::land_pass(const View& live) {
    for (const auto& unit : live.units()) play(unit.death, "land_death");
}

void BattleAudio::toggle(const View& live) { play(cue, "ability_toggle"); }

void BattleAudio::shared(const View& live) {
    play(cue, "select");
    if (!options_.land) return;
    play(cue, "land_tail");
}
'''


def table(**states):
    return {"rows": [{"tag": "Test_SFXEvent", "space": "none test", "land": "none test", **states}]}


class SoundRoutes(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.reachable = sound_routes.routes(SOURCE)

    def problems(self, words=(), uses=None, **states):
        return sound_routes.problems(table(**states), {"test_sfxevent": "Test_SFXEvent"}, self.reachable, set(words), uses or {})

    def test_the_committed_table_matches_the_data_and_the_source(self):
        rows, wanted, reachable, words, uses = sound_routes.load(ROOT)
        self.assertGreater(len(wanted), 250)
        self.assertIn("start_land_casts", uses["force_lightning_ability/sfxevent_activate"])
        self.assertEqual(sound_routes.problems(rows, wanted, reachable, words, uses), [])

    def test_a_land_guard_limits_the_calls_inside_it(self):
        self.assertIn("toggle:ability_toggle", self.reachable["space"])
        self.assertNotIn("toggle:ability_toggle", self.reachable["land"])
        self.assertIn("land_pass:land_death", self.reachable["land"])
        self.assertNotIn("land_pass", self.reachable["space"])
        self.assertNotIn("frame:space_only", self.reachable["land"])
        self.assertNotIn("frame:land_when_held", self.reachable["space"])

    def test_an_early_return_limits_the_rest_of_the_function(self):
        self.assertIn("shared:select", self.reachable["space"])
        self.assertNotIn("shared:land_tail", self.reachable["space"])
        self.assertIn("shared:land_tail", self.reachable["land"])

    def test_a_compared_reason_starts_nothing(self):
        self.assertNotIn("space_pass:land_death", self.reachable["space"])

    def test_a_sound_that_only_the_space_battle_starts_is_reported_on_land(self):
        self.assertEqual(self.problems(space="plays toggle:ability_toggle"), [])
        self.assertIn("a land battle never reaches", "\n".join(self.problems(land="plays toggle:ability_toggle")))

    def test_a_gap_needs_an_issue_and_ends_when_the_sound_can_start(self):
        self.assertEqual(self.problems(land="gap #1 ability_toggle"), [])
        self.assertIn("is not a state", "\n".join(self.problems(land="gap")))
        self.assertIn("is not a state", "\n".join(self.problems(land="gap #1")))
        self.assertIn("can start now", "\n".join(self.problems(space="gap #1 ability_toggle")))

    def test_an_unread_gap_ends_when_a_source_file_names_the_tag(self):
        self.assertEqual(self.problems(land="gap #1 unread"), [])
        self.assertEqual(self.problems(land="gap #1 unread", words=["sfxevent_", "other_sfxevent"]), [])
        self.assertIn("names the tag now", "\n".join(self.problems(land="gap #1 unread", words=["test_sfxevent"])))
        self.assertEqual(self.problems(land="gap #1 unplayed", words=["test_sfxevent"]), [])
        self.assertIn("change the row to unread", "\n".join(self.problems(land="gap #1 unplayed")))

    def test_a_composed_tag_name_counts_as_read(self):
        self.assertTrue(sound_routes.is_read("SFXEvent_HUD_Point_Owned_05_Seconds", {"sfxevent_hud_point_owned_"}))
        self.assertFalse(sound_routes.is_read("SFXEvent_HUD_Point_Owned_05_Seconds", {"sfxevent_", "sfxevent_hud_point"}))
        self.assertTrue(sound_routes.is_read("Test_Ability/SFXEvent_Activate", {"sfxevent_activate"}))

    def test_the_words_of_the_source_files_leave_comments_out(self):
        with tempfile.TemporaryDirectory() as folder:
            (pathlib.Path(folder) / "src").mkdir()
            (pathlib.Path(folder) / "src" / "a.cpp").write_text(
                'read("Read_SFX"); // "Comment_SFX"\nformat("Composed_SFX_{}", 5);\n', encoding="utf-8")
            self.assertEqual(sound_routes.literals(pathlib.Path(folder)), {"read_sfx", "composed_sfx_"})

    def test_a_gap_ends_when_the_registry_has_the_tag_applied_in_a_function_of_the_mode(self):
        def uses(symbol, path=sound_routes.SOURCE):
            return sound_routes.applied([{"tag": "Test_SFXEvent", "applied": [{"code": f"{path}#{symbol}"}]}], SOURCE)
        gap = {"land": "gap #1 unplayed", "words": ["test_sfxevent"]}
        self.assertIn("applied in land_pass", "\n".join(self.problems(uses=uses("BattleAudio::land_pass"), **gap)))
        self.assertIn("applied in frame, shared", "\n".join(self.problems(uses=uses("options_"), **gap)))
        self.assertEqual(self.problems(uses=uses("space_pass"), **gap), [])
        self.assertEqual(uses("land_pass", "apps/viewer/src/other.cpp"), {})

    def test_a_handler_tag_keeps_the_name_of_its_handler(self):
        self.assertEqual(sound_routes.tag_name("Abilities/Hack_Ability/SFXEvent_Activate"), "Hack_Ability/SFXEvent_Activate")
        self.assertEqual(sound_routes.tag_name("Unit_Abilities_Data/Unit_Ability/SFXEvent_X"), "SFXEvent_X")

    def test_a_tag_without_a_row_and_a_row_without_a_tag_are_reported(self):
        self.assertIn("without a row", "\n".join(
            sound_routes.problems({"rows": []}, {"test_sfxevent": "Test_SFXEvent"}, self.reachable, set(), {})))
        self.assertIn("no such sound tag", "\n".join(sound_routes.problems(table(), {}, self.reachable, set(), {})))


if __name__ == "__main__":
    unittest.main()
