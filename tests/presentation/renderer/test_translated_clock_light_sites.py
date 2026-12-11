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

        self.assertIn("renderer.set_effect_clock(this, time);", block)
        self.assertIn('set_material_scalar(asset, "eawr_effect_time", time)', block)

    def test_clock_runs_when_only_translated_surfaces_read_it(self):
        head = text("apps/viewer/src/space_populate_animation.cpp")
        self.assertIn("renderer.shader_translation_enabled()) && effect_sample_ != held_sample", head)

    def test_environment_view_pushes_its_effect_clock(self):
        block = text("apps/viewer/src/space_environment_effects.cpp")
        block = block[block.index("environment_effect_time(effect_tick)"):]
        self.assertLess(block.index("renderer_->set_effect_clock(this, time);"), block.index("set_material_scalar"))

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
        # S-37: the fixed-function blend happens only while the scene's fog is on; translated materials read this value.
        self.assertIn("distance_fog_source::enabled_name", block)
        self.assertIn("globals.enabled", block)
        self.assertLess(block.index("distance_fog_globals_ = globals;"), block.index("global_shader_parameter_set"))

    def test_lighting_inputs_follow_scene_lighting_in_the_source_basis(self):
        # S-38: the sun and spherical lighting are the hand adapters' values, converted to the source basis once per set_lighting.
        source = text("src/presentation/godot/renderer_translation.cpp")
        for line in ("add_shared(Engine::sun_direction, state.sun_vec)", "add_shared(Engine::sun_specular, state.sun_specular)",
                     "add_shared(Engine::sun_diffuse, state.sun_diffuse)", "add_shared(Engine::ambient, state.ambient)",
                     "add_shared(Engine::sh_all, state.sph_all)", "add_shared(Engine::sh_fill, state.sph_fill)",
                     "lighting::render_to_source(render_all)", "lighting::render_to_source(render_fill)",
                     "Engine::sun_object_direction", "lighting::object_space_light_vector("):
            self.assertIn(line, source)
        # Bind and update both supply the whole set (a surface bound without it would refuse naming the input).
        self.assertEqual(source.count("add_lighting(initial, *translation_)"), 1)
        self.assertEqual(source.count("add_lighting(inputs, *translation_)"), 1)
        self.assertEqual(source.count("translation_->sun_toward);"), 2)
        renderer = text("src/presentation/godot/renderer.cpp")
        block = renderer[renderer.index("void GodotRenderer::Impl::set_lighting"):]
        block = block[:block.index("void GodotRenderer::Impl::set_shadows_enabled")]
        self.assertLess(block.index("lighting_ = lighting;"), block.index("apply_translation_lighting();"))
        # A generation installed later reads the scene's lighting too, and before any set_lighting the P0 hemisphere stays.
        head = source[source.index("void GodotRenderer::set_shader_generation"):]
        self.assertIn("impl_->apply_translation_lighting();", head[:head.index("bool GodotRenderer::admitted_shader")])
        self.assertIn("lighting::hemisphere_matrices()", source)
        self.assertIn("ambient_ ? *ambient_ : state.ambient", source)
        ambient = renderer[renderer.index("void GodotRenderer::Impl::set_ambient_light"):]
        ambient = ambient[:ambient.index("void GodotRenderer::Impl::set_distance_fog")]
        self.assertLess(ambient.index("ambient_ = rgb;"), ambient.index("apply_translation_lighting();"))

    def test_pre_set_lighting_specular_is_the_shared_hemisphere_constant(self):
        # Before the first set_lighting the translated materials keep the P0 hemisphere constants the hand adapters use:
        # the shared constant, not a second copy of its three numbers.
        source = text("src/presentation/godot/renderer_translation.cpp")
        block = source[source.index("void GodotRenderer::Impl::apply_translation_lighting"):]
        block = block[:block.index("const auto words")]
        self.assertIn("state.sun_diffuse = lighting::hemisphere_directional;", block)
        self.assertIn("state.specular = lighting::hemisphere_directional;", block)
        self.assertNotIn("1.88F", block)

    def test_the_scene_clock_has_one_writer(self):
        # The environment view and the unit population both push the clock in a space scene: the first claims it, a second
        # writer with a different value is refused and reported once, an equal value is harmless.
        source = text("src/presentation/godot/renderer_translation.cpp")
        block = source[source.index("void GodotRenderer::set_effect_clock"):]
        block = block[:block.index("bool GodotRenderer::Impl::batch_translated_asset")]
        self.assertIn("if (!state->clock_writer) state->clock_writer = writer;", block)
        self.assertIn("if (state->clock_writer == writer) { state->clock[0U] = words; return; }", block)
        self.assertIn("words == state->clock[0U] || state->clock_conflict_reported", block)
        self.assertIn("EAWR-SHADER-ROUTE-0007", block)
        self.assertIn("const void* writer, float seconds", text("include/eawr/presentation/godot/renderer.hpp"))
        # Every caller passes itself, and no caller writes the clock another way.
        for path in ("apps/viewer/src/space_environment_effects.cpp", "apps/viewer/src/space_populate_animation.cpp"):
            self.assertIn("set_effect_clock(this, time)", text(path))
        self.assertIn("void set_effect_clock(const void*, float)", text("tests/presentation/renderer/pose_threads_harness.py"))

    def test_hand_adapter_clock_path_is_unchanged(self):
        self.assertIn('"eawr_effect_time"', text("apps/viewer/src/space_environment_effects.cpp"))
        self.assertIn("eawr_unit_light_scale", text("src/presentation/godot/renderer_instances.cpp"))


if __name__ == "__main__":
    unittest.main()
