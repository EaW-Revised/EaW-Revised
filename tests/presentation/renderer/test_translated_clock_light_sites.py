"""Translated surfaces read the scene clock and the per-object light scale from the data the hand adapters read (S-36)."""

import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]


def text(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8")


class TranslatedClockAndLightScale(unittest.TestCase):
    def test_space_battle_pushes_the_same_clock_it_gives_the_adapters(self):
        block = text("apps/viewer/src/space_populate_animation.cpp")
        block = block[block.index("environment_effect_time("):]
        block = block[:block.index("if (idle_placements_.empty()")]
        # One value, computed once per changed sample, handed to the renderer once and to each adapter asset.

        self.assertIn("renderer.set_effect_clock(time);", block)
        self.assertIn('set_material_scalar(asset, "eawr_effect_time", time)', block)

    def test_clock_runs_when_only_translated_surfaces_read_it(self):
        head = text("apps/viewer/src/space_populate_animation.cpp")
        self.assertIn("renderer.shader_translation_enabled()) && effect_sample_ != held_sample", head)

    def test_environment_view_pushes_its_effect_clock(self):
        block = text("apps/viewer/src/space_environment_effects.cpp")
        block = block[block.index("environment_effect_time(effect_tick)"):]
        self.assertLess(block.index("renderer_->set_effect_clock(time);"), block.index("set_material_scalar"))

    def test_renderer_supplies_time_and_light_scale_without_inventing_values(self):
        source = text("src/presentation/godot/renderer_translation.cpp")
        # TIME is the shared per-frame word; LIGHT_SCALE is the per-entity record the adapters multiply in, (1,1,1) without one.
        self.assertIn("add_shared(Engine::time, translation_->clock)", source)
        self.assertIn("light_scales_.find(entity)", source)
        self.assertIn("add(Engine::light_scale, std::array{rgb[0], rgb[1], rgb[2], 1.0F})", source)
        self.assertIn("std::isfinite(seconds)", source)

    def test_renderer_fog_values_use_the_adapter_constants(self):
        # S-37: FOG_VALS is the (slope, offset) pair the hand adapters bind as eawr_distance_fog_vals, neutral (0, 1) without fog.
        source = text("src/presentation/godot/renderer_translation.cpp")
        self.assertIn("add_shared(Engine::fog, translation_->fog)", source)
        self.assertIn("std::bit_cast<std::uint32_t>(distance_fog_globals_.vals.x)", source)
        renderer = text("src/presentation/godot/renderer.cpp")
        block = renderer[renderer.index("void GodotRenderer::Impl::set_distance_fog"):]
        block = block[:block.index("void GodotRenderer::Impl::apply_wind_params")]
        self.assertIn("lighting::fog_globals(fog)", block)
        self.assertLess(block.index("distance_fog_globals_ = globals;"), block.index("global_shader_parameter_set"))

    def test_hand_adapter_clock_path_is_unchanged(self):
        self.assertIn('"eawr_effect_time"', text("apps/viewer/src/space_environment_effects.cpp"))
        self.assertIn("eawr_unit_light_scale", text("src/presentation/godot/renderer_instances.cpp"))


if __name__ == "__main__":
    unittest.main()
