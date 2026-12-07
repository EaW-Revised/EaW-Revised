"""Every place that draws a team-coloured model hands a translated colorizing surface its per-entity colour (S-33)."""

import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]


def source(name: str) -> str:
    return (ROOT / "apps/viewer/src" / name).read_text(encoding="utf-8")


class TranslatedColourCallSites(unittest.TestCase):
    def test_map_placements_pass_the_team_colour_per_entity(self):
        text = source("map_mode_placements.cpp")
        # The colour goes through the renderer's own answer (the program reads a Colorization parameter), never an
        # effect-name list, right after the instance exists, and only for a placement that has a team colour.
        block = text[text.index("instances.push_back({entity, upload->second.renderer_asset, matrix});"):]
        block = block[:block.index("++unit_instances;")]
        self.assertIn("placement.team_colour", block)
        self.assertIn("translated_colorizes(upload->second.renderer_asset)", block)
        self.assertIn("effect_missing", block)
        self.assertIn("set_unit_colorization(entity,", block)
        self.assertIn("/ 255.0F", block)  # the stored 0..1 value, as the hand adapters and the battle bind it
        self.assertNotRegex(block, r'"[A-Za-z]*(Colorize|Bump|Gloss)[A-Za-z]*"')

    def test_unit_viewer_passes_its_colour_per_entity(self):
        text = source("unit_mode.cpp")
        show = text[text.index("void UnitMode::State::show("):]
        show = show[:show.index("renderer->submit(")]
        self.assertIn("if (colour)", show)
        self.assertIn("translated_colorizes(instance.asset_id)", show)
        self.assertIn("set_unit_colorization(instance.entity_id,", show)
        self.assertNotRegex(show, r'"[A-Za-z]*(Colorize|Bump|Gloss)[A-Za-z]*"')

    def test_hand_adapter_static_override_is_unchanged(self):
        # A hand-adapter surface keeps its per-colour upload and static Colorization binding.
        self.assertIn("scene::colorizes(surface.shader)", source("map_mode_placements.cpp"))
        self.assertRegex(source("unit_mode.cpp"), r'find\("Colorize"\)')


if __name__ == "__main__":
    unittest.main()
