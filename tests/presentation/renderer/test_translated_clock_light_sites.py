"""Translated surfaces read the scene clock and the per-object light scale from the data the hand adapters read (S-36)."""

import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]


def text(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8")


class OneWayToASelector(unittest.TestCase):
    def test_a_shader_name_is_looked_up_only_where_its_mounted_form_is_known(self):
        # Everything else asks scene::mounted_selector or takes a surface of the static scene: a mod's file may be another form.
        found = {path.name for path in (ROOT / "apps/viewer/src").rglob("*.cpp") if "find_legacy_selector(" in path.read_text(encoding="utf-8")}
        self.assertEqual(found, {
            "galactic_scene.cpp", "loading_planet.cpp", "space_environment_surfaces.cpp",  # their plan resolved the name before
            "shader_activation_owner.cpp",  # only asks whether a selector exists
            "text_crawl.cpp",  # chooses the plain form on purpose
        })
        for name in ("galactic/galactic_scene.cpp", "loading_planet.cpp", "space_environment_view.cpp"):
            self.assertIn("scene::mounted_effect_alias(", text("apps/viewer/src/" + name))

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
        self.assertRegex(head, r"renderer\.shader_translation_enabled\(\)\)\s+&& effect_sample_ != held_sample")

    def test_land_map_pushes_its_effect_clock(self):
        block = text("apps/viewer/src/map_mode_units.cpp")
        block = block[block.index("void MapMode::State::pose_units"):]
        self.assertLess(block.index("renderer->shader_translation_enabled()"), block.index("if (!land_population) renderer->set_effect_clock(this, time);"))
        self.assertIn("reads_effect_time(material) && !renderer->translated_asset(", text("apps/viewer/src/map_mode_placements.cpp"))

    def test_environment_view_pushes_its_effect_clock(self):
        block = text("apps/viewer/src/space_environment_effects.cpp")
        block = block[block.index("environment_effect_time(effect_tick)"):]
        self.assertLess(block.index("renderer_->set_effect_clock(this, time);"), block.index("set_material_scalar"))

    def test_renderer_supplies_time_and_light_scale_without_inventing_values(self):
        source = text("src/presentation/godot/renderer_translation.cpp")
        # TIME is the shared per-frame word; LIGHT_SCALE is the per-entity record the adapters multiply in, (1,1,1) without one.
        bind = source[source.index("Current initial;"):source.index("return route::bind(")]
        update = source[source.index("void GodotRenderer::Impl::update_translation("):source.index("void GodotRenderer::Impl::make_second_material(")]
        self.assertIn("initial.add_shared(Engine::time, translation_->clock);", bind)
        self.assertIn("add_object_values(initial, {1.0F, 1.0F, 1.0F});", bind)
        self.assertIn("inputs.add_shared(Engine::time, translation_->clock);", update)
        self.assertIn("const auto light = light_scales_.find(entity);", update)
        self.assertIn("events.light = light->second;", update)
        self.assertEqual(update.count("add_object_values(inputs, events.light, events.opacity, events.bend);"), 2)
        # Its alpha is 1 for an object that does not fade, and the object's own opacity otherwise (SAC-33).
        self.assertIn("const std::array<float, 3U>& rgb, const float alpha = 1.0F,\n", source)
        self.assertIn("shader_material::object_values(rgb, alpha, bend)", source)
        self.assertIn("{Engine::light_scale, {light[0], light[1], light[2], opacity}}", text("include/eawr/presentation/shader_material.hpp"))
        self.assertIn("float opacity{1.0F};", text("src/presentation/godot/renderer_internal.hpp"))
        self.assertIn("std::isfinite(seconds)", source)

    def test_an_effect_gets_the_fog_range_and_the_switch_apart(self):
        # S-37, R-FOG-10: FOG_VALS is the (slope, offset) pair of the environment's range, also with the fog off.
        source = text("src/presentation/godot/renderer_translation.cpp")
        self.assertIn("add_shared(Engine::fog, state.fog)", source)
        self.assertIn("std::bit_cast<std::uint32_t>(effect_fog_.x), std::bit_cast<std::uint32_t>(effect_fog_.y)", source)
        self.assertIn("lighting::FogVals effect_fog_{lighting::effect_fog_vals(std::nullopt)};", text("src/presentation/godot/renderer_internal.hpp"))
        renderer = text("src/presentation/godot/renderer.cpp")
        block = renderer[renderer.index("void GodotRenderer::Impl::set_distance_fog"):]
        block = block[:block.index("void GodotRenderer::Impl::apply_wind_params")]
        self.assertIn("lighting::fog_globals(fog)", block)
        # S-37: the fixed-function blend happens only while the scene's fog is on; translated materials read this value.
        writer = renderer[renderer.index("void write_distance_fog("):]
        writer = writer[:writer.index("GodotRenderer::Impl::Impl(")]
        self.assertIn("distance_fog_source::enabled_name", writer)
        self.assertIn("globals.enabled", writer)
        self.assertLess(block.index("effect_fog_ = lighting::effect_fog_vals(fog);"), block.index("apply_translation_fog();"))
        self.assertLess(block.index("apply_translation_fog();"), block.index("write_distance_fog(*rendering);"))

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
        self.assertEqual(source.count("add_lighting(initial, *translation_, scene != ShaderScene::world)"), 1)
        self.assertEqual(source.count("add_lighting(inputs, *translation_, prepared.scene != ShaderScene::world)"), 2)
        calls = " ".join(source.split())
        self.assertEqual(calls.count("current(initial, translation_->camera, view_transform_, Transform3D(), "
                                     "translation_->sun_toward, true);"), 1)
        self.assertEqual(calls.count("current(inputs, translation_->camera, view_transform_, "
                                     "prepared.merged ? Transform3D() : place * prepared.mesh, "
                                     "translation_->sun_toward, surface.program->bone_inputs);"), 1)
        # SAC-38: a changed transform supplies the determinant check. A cached decision
        # still needs the same world placement when a motion-dependent input is evaluated.
        place = "place = world_transform(instance); place_computed = true;"
        self.assertEqual(calls.count(place), 2)
        self.assertIn("const bool transform_changed = moved || bone_changed || !saved.transform_checked;", calls)
        self.assertIn("} else { " + place + " const auto determinant = place.basis.determinant();", calls)
        self.assertIn("if (!place_computed) { " + place + " } Current inputs; current(inputs, translation_->camera,", calls)
        renderer = text("src/presentation/godot/renderer.cpp")
        block = renderer[renderer.index("void GodotRenderer::Impl::set_lighting"):]
        block = block[:block.index("void GodotRenderer::Impl::set_shadows_enabled")]
        self.assertLess(block.index("lighting_ = lighting;"), block.index("apply_translation_lighting();"))
        # SAC-30, SAC-33: the shadow follows the light, not a fog of war, and its colour reaches an object that fades too.
        self.assertIn("if (resource.material.is_valid() && batch_translated_asset(asset)) translated_shadows(*rendering, asset);", block)
        self.assertIn("apply_lighting_params(*rendering, resource.second->material);", block)
        # A generation installed later reads the scene's lighting too, and before any set_lighting the P0 hemisphere stays.
        head = source[source.index("void GodotRenderer::set_shader_generation"):]
        self.assertIn("impl_->apply_translation_lighting();", head[:head.index("bool GodotRenderer::admitted_shader")])
        self.assertIn("lighting::hemisphere_matrices()", source)
        self.assertIn("ambient_ ? *ambient_ : state.ambient", source)
        ambient = renderer[renderer.index("void GodotRenderer::Impl::set_ambient_light"):]
        ambient = ambient[:ambient.index("void GodotRenderer::Impl::set_distance_fog")]
        self.assertLess(ambient.index("ambient_ = rgb;"), ambient.index("apply_translation_lighting();"))

    def test_the_background_of_a_space_map_has_its_own_light_and_place(self):
        # SAC-31: sun and ambient only, no fog blend, a sky at the far end and a planet in its depth band.
        source = text("src/presentation/godot/renderer_translation.cpp")
        block = source[source.index("void add_lighting("):source.index("void GodotRenderer::Impl::apply_translation_fog")]
        background = block[block.index("if (background) {"):block.index("return;")]
        for line in ("Engine::sh_all, state.background_sph_all", "Engine::sh_fill, state.background_sph_fill"):
            self.assertIn(line, background)
        self.assertLess(block.index("Engine::fog, state.fog"), block.index("if (background) {"))
        self.assertIn("lighting::background_irradiance(render_all, render_fill, ambient)", source)
        self.assertIn("!translation_ || description.own_program_only ||", source)
        surfaces = text("apps/viewer/src/space_environment_surfaces.cpp")
        self.assertIn("sky ? GodotRenderer::ShaderScene::sky : planet ? GodotRenderer::ShaderScene::planet", surfaces)
        # Either planet effect gets the light and the place of the background.
        self.assertIn('surface.route == space::SceneRoute::planet || assets::same_effect(surface.shader, "Planet_Deathstar.fx")', surfaces)
        self.assertNotIn("upload_background_depth_reset", surfaces) # it never wrote a depth (BP-75)
        # Refused by the evaluated pass, not by the one a blend switch starts with.
        self.assertIn("scene != ShaderScene::planet || !shader_material::blends_with_depth(*bound.program, bound.instance)", source)
        # One program for every place: nothing is compiled after the activation (SAC-04, SAC-06).
        self.assertIn("shader_material::background_uniform", source)
        self.assertNotIn("material.program.insert", source)
        self.assertIn("work.late_compiles += compiled() - before", source)
        # SAC-39: a solid program without a position of its own gets one for a sky and for a planet in its depth band, and only there.
        self.assertIn("if (scene == ShaderScene::sky || banded) {", source)
        self.assertIn("banded = depth_scale != 1.0F && holds_floating_depth(", source)
        self.assertEqual(source.count("shader_material::background_program("), 1)
        # What the translator refused above, and a dome with vertices made for our own program, never go to it.
        self.assertEqual(surfaces.count("own_program_only = true"), 1)
        dome = text("apps/viewer/src/land_look.cpp")
        self.assertEqual(dome[dome.index("compose_sky("):dome.index("parse_water_look(")].count("own_program_only = true"), 1)

    def test_a_lower_technique_is_named_by_the_upload_that_draws_it(self):
        # SAC-37: usable_shader and the probe bind a surface without drawing it, so they must not name what is drawn.
        source = text("src/presentation/godot/renderer_translation.cpp")
        self.assertEqual(source.count("route::lower_technique("), 1)
        question = source[source.index("GodotRenderer::Impl::prepare_translation("):source.index("GodotRenderer::Impl::bind_translation(")]
        self.assertIn("route::late_refusal(", question)
        upload = source[source.index("GodotRenderer::Impl::upload_translation("):source.index("GodotRenderer::Impl::upload(")]
        drawn = upload[upload.index("if (uploaded) {"):upload.index("return Result::success(true);\n            }\n            log_translation(")]
        self.assertIn("route::lower_technique(", drawn)

    def test_pre_set_lighting_specular_is_the_shared_hemisphere_constant(self):
        # Before the first set_lighting the translated materials keep the P0 hemisphere constants the hand adapters use:
        # the shared constant, not a second copy of its three numbers.
        source = text("src/presentation/godot/renderer_translation.cpp")
        block = source[source.index("void GodotRenderer::Impl::apply_translation_lighting"):]
        block = block[:block.index("const auto words")]
        self.assertIn("state.sun_diffuse = lighting::hemisphere_directional;", block)
        self.assertIn("state.specular = lighting::hemisphere_directional;", block)
        self.assertNotIn("1.88F", block)

    def test_a_fade_reaches_a_translated_object_once(self):
        # SAC-33: as the light scale's alpha, never as the engine's own transparency on top; and an object at full strength costs
        # no lookup and no second material.
        source = text("src/presentation/godot/renderer_translation.cpp")
        update = source[source.index("void GodotRenderer::Impl::update_translation("):]
        update = update[:update.index("void GodotRenderer::Impl::make_second_material(")]
        self.assertIn("events.opacity = instance.opacity;", update)
        self.assertNotIn("opacities_", update)
        self.assertIn("surface.instance.blend_on != prepared.uploaded_blend", update)
        # The asset's own material is written in every case.
        self.assertIn("rendering.material_set_param(resource.material,", update)
        instances = text("src/presentation/godot/renderer_instances.cpp")
        opacity = instances[instances.index("void GodotRenderer::Impl::apply_unit_opacity("):]
        opacity = opacity[:opacity.index("GodotRenderer::Impl::set_material_priority(")]
        # FW-31: so does a surface whose effect reads no strength.
        self.assertIn("const bool solid = translated || (resource != resources_.end() && legacy::keeps_strength(resource->second.description));", opacity)
        self.assertIn("instance_geometry_set_transparency(instance.rid, solid ? 0.0F : 1.0F - clamped)", opacity)
        self.assertIn("instance.faded_out = clamped <= 0.0F || (clamped < 1.0F && instance.shadow_only);", opacity)
        # A fading object is drawn as one thing, and only then is there work before a picture.
        self.assertIn("resource.second->material, render_pass_priority(RenderPass::opaque));", source)
        self.assertIn("following_fades_ == !fading_objects_.idle()", instances)
        # Whoever shows a part wakes its object: the other callers only work out again what is on the screen.
        backend = "".join(path.read_text(encoding="utf-8") for path in sorted((ROOT / "src/presentation/godot").glob("*.cpp")))
        calls = re.findall(r"\bapply_visibility\((.*)\);", backend)
        self.assertGreater(len(calls), 5)
        self.assertEqual([call for call in calls if not call.endswith(("instance.visible", "instance->visible", "instance->second.visible"))], [])
        # A mesh that arrives later gets its pipelines when it arrives, and a moving skin with its skeleton.
        admit = text("src/presentation/godot/renderer_upload.cpp")
        admit = admit[admit.index("bool GodotRenderer::Impl::admit_resource("):admit.index("void GodotRenderer::Impl::evict_resource(")]
        self.assertIn("prepare_second_material(rendering, asset, resource);", admit)
        self.assertIn("instance_attach_skeleton(item.instance, item.skeleton)", source)
        # Whoever changes what an asset's material holds changes its second material too.
        upload = text("src/presentation/godot/renderer_upload.cpp")
        self.assertEqual(upload.count("configure_material(rendering, resource.description, resource.material,"),
                         upload.count("configure_second_material(rendering, resource);"))

    def test_the_scene_clock_has_one_writer(self):
        # The environment view and the unit population both push the clock in a space scene: the first claims it, a second
        # writer with a different value is refused and reported once, an equal value is harmless.
        source = text("src/presentation/godot/renderer_translation.cpp")
        block = source[source.index("void GodotRenderer::set_effect_clock"):]
        block = block[:block.index("bool GodotRenderer::Impl::batch_translated_asset")]
        self.assertIn("if (!state->clock_writer) state->clock_writer = writer;", block)
        self.assertIn("if (state->clock_writer == writer) {", block)
        self.assertIn("if (state->clock[0U] != words) state->invalidate();", block)
        self.assertIn("state->clock[0U] = words;", block)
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

    def test_only_the_fog_range_has_a_way_back(self):
        # S-37: an effect that cannot calculate with the present range is calculated again with the last one that worked. Both ways
        # an object is drawn use it, alone and in a group, and no other value of an earlier environment is kept.
        source = text("src/presentation/godot/renderer_translation.cpp")
        update = source[source.index("void GodotRenderer::Impl::update_translation("):]
        group = source[source.index("void GodotRenderer::Impl::bind_translation_group("):]
        group = group[:group.index("void GodotRenderer::Impl::report_translation_batches(")]
        self.assertLess(update.index("route::with_fog_pair(translation_->fog, prepared.last->usable_fog, evaluate, refused)"),
                        update.index("instance.translation_failed = true;"))
        self.assertIn("route::with_fog_pair(translation_->fog, found->second.last->usable_fog,", group)
        self.assertEqual(source.count("inputs.replace_shared(Engine::fog, fog);"), 3)
        self.assertEqual(source.count("replace_shared("), 4)
        self.assertIn("retained.last->usable_fog = translation_->fog;", source)

    def test_every_evaluation_supplies_the_bend_value(self):
        # SAC-40: an effect may read it in any stage, or declare it and not read it. An evaluation without it fails, and the object or
        # the group would stay hidden. So whoever evaluates takes the whole list of object values.
        source = (ROOT / "src/presentation/godot/renderer_translation.cpp").read_text(encoding="utf-8")
        update = source[source.index("void GodotRenderer::Impl::update_translation("):]
        group = source[source.index("void GodotRenderer::Impl::bind_translation_group("):]
        group = group[:group.index("void GodotRenderer::Impl::report_translation_batches(")]
        self.assertIn("add_object_values(inputs, key.has_light ? rgb(key.light)", group)
        self.assertIn("surface.update(inputs.values(), colour)", group)
        self.assertNotIn("add(Engine::wind_bend", source)
        self.assertEqual(source.count("surface.update("), 3)
        self.assertEqual(update.count("return surface.update(inputs.values(), events.colour);"), 2)

if __name__ == "__main__":
    unittest.main()
