"""Legacy #9305, WGUI-187: the pending-battle and auto-resolve dialogs take the faction colour resolver.

Retail (debug build): the auto-resolve dialogs (space and land invasion) tint the two faction icons and colour each
combatant list entry with the option-dependent faction colour; the pending-battle shell's left and right graph take the
local faction and its enemy through the same getter. The progress dialog's faction NAME is a plain text set and is not
coloured by it. The headless contracts (galactic_scene_tests, galactic_battle_dialog_tests) cover the resolver rule and the
side colours; this file pins the production hand-offs that connect them, so removing or inverting one fails here.
"""
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
GALACTIC = ROOT / "apps/viewer/src/galactic"


def text(name):
    return (GALACTIC / name).read_text(encoding="utf-8")


class BattleDialogFactionColours(unittest.TestCase):
    def test_live_side_colours_come_from_the_resolver(self):
        mode = text("galactic_mode.cpp")
        lambda_at = mode.index("names.side = [&state](const auto owner)")
        body = mode[lambda_at:mode.index("names.type = ", lambda_at)]
        self.assertIn("state.owner_display_colour(owner)", body)
        self.assertIn("galactic_view::set_battle_side_colours(side, authored, resolved);", body)
        self.assertNotIn("side.colour = {affiliation->primary", body)

    def test_owner_display_colour_is_the_one_headless_resolver(self):
        mode = text("galactic_mode.cpp")
        start = mode.index("GalacticMode::State::owner_display_colour(")
        body = mode[start:mode.index("void GalacticMode::State::apply_options_faction_colours", start)]
        self.assertIn("galactic_view::resolved_owner_colour(*content, owner,", body)
        self.assertIn("simplified_faction_colours()", body)

    def test_option_change_rebuilds_the_dialog_sides(self):
        mode = text("galactic_mode.cpp")
        start = mode.index("void GalacticMode::State::apply_options_faction_colours")
        body = mode[start:mode.index("void GalacticMode::State::submit_strategic_speed", start)]
        self.assertIn("++battle_metadata_generation;", body)

    def test_each_retail_coloured_control_reads_the_resolver_colour(self):
        dialog = text("battle_dialog.cpp")
        # The combatant list, the graph stack and the two faction icons.
        self.assertRegex(dialog, r"const auto& colour = view_\.sides\[side\]\.resolved_colour\(\);\s+list->set_item_custom_fg_color")
        self.assertIn("stack->set_self_modulate(Color(side.resolved_colour()[0], side.resolved_colour()[1], side.resolved_colour()[2]));", dialog)
        self.assertIn('const auto& colour = view_.sides[id == "IDC_DEFENDER_ICON" ? 0 : 1].resolved_colour();', dialog)
        # The faction name is not a resolver surface in retail: it keeps the authored faction colour.
        name = dialog[dialog.index('if (view_.phase == BattleDialogPhase::progress && id == "IDC_STATIC")'):]
        name = name[:name.index("if (auto* image")]
        self.assertIn("view_.sides[side].colour", name)
        self.assertNotIn("resolved_colour", name)

    def test_nothing_else_reads_the_side_colours(self):
        # Every consumer of BattleDialogSide's colours was traced (legacy #9305); a new one needs its retail rule first.
        resolver_readers, authored_readers = set(), set()
        for path in sorted(GALACTIC.glob("*.cpp")) + sorted(GALACTIC.glob("*.hpp")):
            source = path.read_text(encoding="utf-8")
            if re.search(r"resolved_colour\(\)|resolver_colour", source):
                resolver_readers.add(path.name)
            if re.search(r"(?:sides|join_sides)\[[^\]]*\]\.colour|side\.colour", source):
                authored_readers.add(path.name)
        self.assertEqual(sorted(resolver_readers), ["battle_dialog.cpp", "battle_dialog_model.hpp"])
        self.assertEqual(sorted(authored_readers), ["battle_dialog.cpp", "battle_dialog_model.hpp"])


class ReinforcementPointRadar(unittest.TestCase):
    """Retail: a reinforcement point's radar colour is its owner faction's option-dependent colour outside multiplayer
    tactical games (campaign battles); in multiplayer tactical games it is the lobby colour, and a point that is also a
    capture point defers to the capture point's getter. Reinforcement points are placed units on land maps, so they take
    the same per-instance radar row as every other unit (#9641): the campaign gate and the capture endpoint already apply."""

    def test_reinforcement_points_are_radar_rows_like_every_instance(self):
        hud = (ROOT / "apps/viewer/src/map_mode_hud.cpp").read_text(encoding="utf-8")
        loop = "for (const auto& instance : latest->instances()) {"
        start = hud.index(loop, hud.index("minimap_squadrons.consume(live, to_double);"))
        body = hud[start:hud.index("participant_blip_colour(instance, blip.type, blip);", start)]
        # The only early exit before the colour step is the squadron member rule (MM-15); no per-type admission filter.
        self.assertEqual(len(re.findall(r"\bcontinue;", body)), 1, body)
        self.assertIn("MinimapOrderedKeys member_ids(live.squadron_of());", hud)
        self.assertIn("MinimapOrderedKeys team_ids(live.squadron_members());", hud)
        self.assertIn("if (member_ids.contains(entity) || team_ids.contains(entity)) continue;", body)
        self.assertNotIn("reinforcement", body.lower())
        self.assertNotIn("marker", body.lower())

    def test_placed_reinforcement_points_are_instances(self):
        land = (ROOT / "src/skirmish/land_start.cpp").read_text(encoding="utf-8")
        self.assertIn("if (!placement.marker || placement.reinforcement_point) add(placement.type);", land)


if __name__ == "__main__":
    unittest.main()
