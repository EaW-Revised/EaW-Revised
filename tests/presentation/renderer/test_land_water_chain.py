"""Land water texture chain and terrain blend layer structure (MT-02, legacy #6764)."""

import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]


class LandWaterChainStructure(unittest.TestCase):
    def test_water_lookup_completes_the_mip_chain_on_the_loading_thread(self):
        # The water plane and the river / track / water-decoration textures are sampled with linear mip filtering, so a
        # single-level mod texture must not reach the GPU as one level. compose_water gets a lookup that wraps the plain
        # one and completes the chain inside a load-profile scope; it must not be handed the plain lookup.
        text = (ROOT / "apps/viewer/src/map_mode_ready.cpp").read_text(encoding="utf-8")
        start = text.index("water_lookup_texture = [&context]")
        lookup = text[start:text.index("\n            };\n", start)]
        self.assertLess(lookup.index("context.land_texture(declared)"), lookup.index("assets::extend_mip_chain("))
        self.assertIn("assets::extend_mip_chain(*texture, assets::ChainKind::colour)", lookup)
        self.assertIn("core::load_profile::Phase::texture", lookup)
        self.assertRegex(text, r"compose_water\(\*state\.renderer, map, mesh, water_lookup_texture,")

    def test_blended_ground_and_water_keep_the_original_order(self):
        # FOW-04/05: ground tracks, silhouettes, water, tracks on the water, then grass and other see-through objects.
        # Water writes depth; tracks and grass do not.
        header = (ROOT / "include/eawr/presentation/renderer.hpp").read_text(encoding="utf-8")
        values = {name: int(value) for name, value in
                  re.findall(r"std::int32_t (\w+_priority) = (-?\d+);", header)}
        # LSD-09: the sky lies behind all of them, the sun or moon on its dome.
        # S-42: a solid object that blends, such as a mod's grass that writes depth, comes after the ground and before the rest.
        order = ["sky_dome_priority", "sky_additive_priority", "ground_track_priority", "blended_solid_priority", "soft_solid_priority",
                 "silhouette_mark_priority", "silhouette_draw_priority", "water_priority", "water_track_priority"]
        self.assertEqual(sorted(values, key=values.get), order)
        # A fading hull keeps the priority of the solid pass, so the sky must lie below that one.
        passes = header[header.index("render_pass_priority(const RenderPass pass)"):]
        solid = int(re.search(r"case RenderPass::opaque: return (-?\d+);", passes).group(1))
        self.assertLess(values["sky_additive_priority"], solid)
        self.assertLess(values["water_track_priority"], -1)  # -1 is the beacon outline, 0 every see-through object
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        self.assertIn('{{"eawr_water_color", color}}, water_priority)', look)
        self.assertIn("pass == terrain::TrackPass::track ? ground_track_priority : water_track_priority", look)
        self.assertIn("cull_disabled, depth_draw_never, blend_mix", look)
        self.assertIn("std::int32_t priority = sky_dome_priority;", look)
        self.assertEqual(look.count("priority = sky_additive_priority;"), 2, "an additive dome layer and the sun or moon")
        shaders = (ROOT / "apps/viewer/src/land_look_shaders.hpp").read_text(encoding="utf-8")
        water = shaders[shaders.index("water_shader = "):]
        self.assertIn("depth_draw_always", water[:water.index("void fragment()")])
        grass = (ROOT / "src/presentation/godot/legacy/grass.hpp").read_text(encoding="utf-8")
        self.assertIn("blend_mix, depth_draw_never,", grass)

    def test_only_the_waves_read_the_picture_and_they_are_tiles(self):
        # A material that reads the picture already drawn makes the engine copy it in every frame that draws the material. So the
        # one look that does is cut into tiles that leave the frame on their own; the clock and the texture are shared by all.
        shaders = (ROOT / "apps/viewer/src/land_look_shaders.hpp").read_text(encoding="utf-8")
        readers = [name for name in ("soft_shore_water", "waves_water", "lava_water", "ice_water", "water_shader")
                   if "hint_screen_texture" in shaders[shaders.index(f"constexpr std::string_view {name} = "):].split(')GODOT"')[0]]
        self.assertEqual(readers, ["waves_water"])
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        self.assertIn("const bool tiled = (look == WaterLook::waves || look == WaterLook::mirror) && result.plane->family != 2 && result.plane->family != 3;", look)
        self.assertIn('{"eawr_diffuse", std::string{"shared:water-waves"}}', look)
        self.assertIn("global uniform float eawr_water_time;", shaders)
        units = (ROOT / "apps/viewer/src/map_mode_units.cpp").read_text(encoding="utf-8")
        self.assertIn("if (water.moving) renderer->set_water_time(water_time);", units)

    def test_own_steps_of_the_plane_keep_the_order_the_depth_and_the_fog_of_war(self):
        # Every step, ice and lava included, stays in the blended pass at the water's place, writes depth and goes through the
        # same upload that adds the fog of war and the distance fog, so units, silhouettes and tracks in the water keep their order.
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        material = look[look.index("WaterMaterial water_material("):look.index("core::Result<WaterComposition> compose_water(")]
        self.assertIn("unshaded, cull_disabled, depth_draw_always, blend_mix;", material)
        self.assertIn("water.bindings, water_priority, water.textures)", look)
        self.assertIn("water_with_fogs(renderer, std::move(program), effect, fog, live_fog.has_value())", look)
        self.assertEqual(look.count("RenderPass::transparent"), 1 + look[:look.index("compose_water(")].count("RenderPass::transparent"))
        shaders = (ROOT / "apps/viewer/src/land_look_shaders.hpp").read_text(encoding="utf-8")
        for name in ("soft_shore_water", "waves_water", "lava_water", "ice_water"):
            body = shaders[shaders.index(f"constexpr std::string_view {name} = "):]
            body = body[:body.index(')GODOT"')]
            with self.subTest(name):
                # The fog steps edit the first ALBEDO statement and need the opacity set for the blended pass.
                self.assertEqual(body.count("    ALBEDO = "), 1)
                self.assertIn("    ALPHA = ", body)
        # The view through the water is the picture already drawn, which holds the fog of war once: it is divided out there and
        # the whole colour multiplied, so the ground under the water is not darkened twice.
        waves = shaders[shaders.index("waves_water = "):]
        self.assertEqual(waves[:waves.index(')GODOT"')].count("/ EAWR_GROUND_SIGHT"), 1)
        fogs = look[look.index("std::string water_with_fogs("):look.index("std::string terrain_shader(")]
        self.assertLess(fogs.index("shader.replace(at, sight.size(), map_fog"), fogs.index("with_map_fog(std::move(shader), live)"))
        # LWD-26: the colour is cut at 1 behind the clouds and the fog of war and before the distance fog, never in the program.
        self.assertLess(fogs.index("with_map_fog(std::move(shader), live)"), fogs.index('"clamp("'))
        self.assertLess(fogs.index('"clamp("'), fogs.index("distance_fog_source::fogged("))
        for name in ("lava_water", "ice_water", "waves_water"):
            body = shaders[shaders.index(f"constexpr std::string_view {name} = "):]
            written = next(line for line in body.splitlines() if line.startswith("    ALBEDO = "))
            self.assertNotIn("clamp", written, name)

    def test_ground_without_a_fog_of_war_grid_takes_the_step_of_full_sight(self):
        # R-FOG-09: both ways fade the ground by its own curve first and the fog-of-war step by the other effect's curve.
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        ground = look[look.index("std::string ground_with_fogs("):look.index("std::string water_with_fogs(")]
        self.assertIn('fogged(shader, renderer.fog_curve("TerrainRenderBump.fx"))', ground)
        self.assertIn('sight_curve = renderer.fog_curve("TerrainFogOfWar.fx");', ground)
        without, grid = ground[ground.index("if (!map_fog) {"):].split("\n    }\n", 1)
        self.assertIn('with_fogged_multiply(*faded, "vec3(1.0)", sight_curve)', without)
        self.assertIn("return seen ? std::move(*seen)", without)
        self.assertIn('with_fogged_multiply(with_map_fog_inputs(*faded, live), "eawr_fog_attenuation()", sight_curve)', grid)

    def test_the_default_draws_water_with_the_mirror_picture_and_ice_and_lava_without(self):
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        choice = look[look.index("WaterLook drawn_water_look("):look.index("WaterLook cheaper_water_look(")]
        self.assertIn("if (wanted != WaterLook::standard) return wanted;", choice)
        self.assertIn("return plane && plane->family != 2 && plane->family != 3 ? WaterLook::mirror : WaterLook::soft_shore;", choice)
        # The ground and the objects join the picture when they are uploaded, so the choice is settled before.
        ready = (ROOT / "apps/viewer/src/map_mode_ready.cpp").read_text(encoding="utf-8")
        self.assertLess(ready.index("state.water_drawn = land_look::drawn_water_look(state.water_look,"), ready.index("land_look::compose_water("))
        self.assertIn('case WaterLook::stand_in: break;', look)  # still there to choose: "stand-in"
        types = (ROOT / "apps/viewer/src/map_mode_types.hpp").read_text(encoding="utf-8")
        self.assertIn("water_look{land_look::WaterLook::standard}", types)

    def test_a_refused_step_falls_back_to_the_next_cheaper_one_with_a_note(self):
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        compose = look[look.index("core::Result<WaterComposition> compose_water("):]
        refused = compose[compose.index("result.refused = "):]
        self.assertLess(refused.index("look = cheaper_water_look(look, result.plane->family);"), refused.index("if (result.plane && look == WaterLook::stand_in)"))
        cheaper = look[look.index("WaterLook cheaper_water_look("):]
        cheaper = cheaper[:cheaper.index("\n}\n")]
        self.assertIn("if (family == 2) return WaterLook::stand_in;", cheaper)
        self.assertIn("if (look == WaterLook::mirror) return family == 3 ? WaterLook::soft_shore : WaterLook::waves;", cheaper)
        self.assertIn("return look == WaterLook::waves && family != 3 ? WaterLook::soft_shore : WaterLook::stand_in;", cheaper)
        ready = (ROOT / "apps/viewer/src/map_mode_ready.cpp").read_text(encoding="utf-8")
        note = ready[ready.index("void publish_water_note("):]
        self.assertIn("EAWR-LOAD-1243", note[:note.index("publish_viewer_load_notes(")])
        self.assertEqual(ready.count("publish_water_note("), 3)  # itself, the refused picture and the refused program
        # Every upload of the plane is noted before anything after it can fail, and a refused step gives them all back.
        upload = compose[compose.index("const auto upload = "):]
        self.assertLess(upload.index("renderer.upload("), upload.index("tried.push_back(next_asset);"))
        self.assertLess(upload.index("tried.push_back(next_asset);"), upload.index("renderer.declare_fog_consumer("))
        loop = compose[compose.index("while (result.plane"):compose.index("result.look = look;")]
        self.assertLess(loop.index("tried.clear();"), loop.index("static_cast<void>(renderer.release(asset));"))
        self.assertLess(loop.index("static_cast<void>(renderer.release(asset));"), loop.index("continue;"))
        # The picture goes when nothing reads it.
        self.assertEqual(ready.count("state.renderer->drop_mirror();"), 2)
        source = (ROOT / "src/presentation/godot/renderer_materials.cpp").read_text(encoding="utf-8")
        setup = source[source.index("::set_mirror(GodotRenderer::MirrorPicture mirror) {"):source.index("::free_mirror(")]
        self.assertLess(setup.index("texture_get_rd_texture(rendering->viewport_get_texture(mirror_viewport_)).is_valid()) return true;"),
                        setup.rindex("free_mirror(*rendering);"))

    def test_the_mirror_picture_of_water_starts_white_and_only_ice_reads_empty_places(self):
        # LWD-18. Over an empty place a surface that only adds light would count as solid and darken the water.
        source = (ROOT / "src/presentation/godot/renderer_materials.cpp").read_text(encoding="utf-8")
        setup = source[source.index("::set_mirror(GodotRenderer::MirrorPicture mirror) {"):source.index("::free_mirror(")]
        self.assertIn("environment_set_bg_color(mirror_environment_, Color(1.0F, 1.0F, 1.0F));", setup)
        self.assertIn("viewport_set_transparent_background(mirror_viewport_, mirror_->empty_places);", setup)
        # No bloom (LWD-16): the scene's compositor has it, so the mirror camera has one with the decode alone.
        self.assertIn("rendering->camera_set_compositor(mirror_camera_, mirror_compositor_);", setup)
        self.assertEqual(setup.count("effects.push_back("), 1)
        self.assertIn("effects.push_back(stored_compositor_.effect);", setup)
        # The white background lights nothing.
        self.assertIn("ENV_AMBIENT_SOURCE_DISABLED", setup)
        self.assertIn("ENV_REFLECTION_SOURCE_DISABLED", setup)
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        self.assertIn("result.empty_places = plane->family == 3;", look)
        shaders = (ROOT / "apps/viewer/src/land_look_shaders.hpp").read_text(encoding="utf-8")
        waves = shaders[shaders.index("waves_water = "):shaders.index("ice_water = ")]
        self.assertNotIn("mirrored.a", waves)
        self.assertIn("mirrored.a", shaders[shaders.index("ice_water = "):])

    def test_the_mirror_picture_costs_no_second_shadow_map(self):
        # The mirror camera sees its own layer only. Its light has no shadow, the scene camera does not see that light, and the
        # sun of the scene is not on the layer, so only the scene's view draws the shadow map.
        source = (ROOT / "src/presentation/godot/renderer_materials.cpp").read_text(encoding="utf-8")
        setup = source[source.index("::set_mirror(GodotRenderer::MirrorPicture mirror) {"):source.index("::free_mirror(")]
        self.assertIn("camera_set_cull_mask(mirror_camera_, GodotRenderer::mirror_layer)", setup)
        self.assertIn("light_set_shadow(mirror_light_, false)", setup)
        self.assertIn("instance_set_layer_mask(mirror_light_instance_, GodotRenderer::mirror_layer)", setup)
        self.assertIn("camera_set_cull_mask(camera_, 0xFFFFFU & ~GodotRenderer::mirror_layer)", setup)
        renderer = (ROOT / "src/presentation/godot/renderer.cpp").read_text(encoding="utf-8")
        self.assertNotIn("instance_set_layer_mask(sun_instance_", renderer)
        # Without the picture nothing changes: no second camera, no other program for the ground.
        ready = (ROOT / "apps/viewer/src/map_mode_ready.cpp").read_text(encoding="utf-8")
        self.assertLess(ready.index("if (state.water_drawn == land_look::WaterLook::mirror) {"), ready.index("state.renderer->set_mirror("))
        self.assertEqual(ready.count("set_mirror("), 1)
        # LWD-17: the type of the object decides, piece by piece. Types share models, so neither a model nor its file name does. The
        # ground takes part on its own; the water and the tracks name nothing and have no part.
        ground = (ROOT / "apps/viewer/src/map_mode_ready_terrain.cpp").read_text(encoding="utf-8")
        self.assertIn("renderer->set_mirrored(next_entity);", ground)
        for name, call in (("map_mode_placements.cpp", "renderer->set_object_type(entity, placement.object_id);"),
                           ("space_populate_arrivals.cpp", "if (owner) renderer.set_object_type(entity, owner->object_id);")):
            self.assertEqual((ROOT / "apps/viewer/src" / name).read_text(encoding="utf-8").count(call), 1, name)
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        self.assertNotIn("set_mirrored(", look)
        self.assertNotIn("set_object_type(", look)
        self.assertNotIn("mirror", (ROOT / "src/presentation/godot/renderer_upload.cpp").read_text(encoding="utf-8"))
        self.assertIn("water_drawn == land_look::WaterLook::mirror ? land_look::ground_in_mirror(std::move(program)) : program;", ground)

    def test_terrain_blend_layers_are_mipped_by_the_renderer(self):
        # The terrain blend layers keep the plain lookup on purpose: the shared texture array takes the top level only,
        # resizes every layer to one edge and regenerates the whole chain, so no chain work belongs on the loading thread.
        ready = (ROOT / "apps/viewer/src/map_mode_ready.cpp").read_text(encoding="utf-8")
        self.assertRegex(ready, r"register_terrain_blend\(\*state\.renderer, blend\.value\(\),\s*map\.terrain->materials, context\.land_texture,")
        upload = (ROOT / "src/presentation/godot/renderer_mesh_upload.cpp").read_text(encoding="utf-8")
        # The staged load makes the layers on a worker (prepare_terrain_blend with the same plain lookup); the layer image work
        # (top level, resize, regenerated chain) is the renderer's prepare_array_layer, whichever thread calls it.
        self.assertRegex(ready, r"prepare_terrain_blend\(\*context\.land_blend, context\.map->terrain->materials,\s*context\.land_texture,")
        start = upload.index("prepare_array_layer(const assets::Texture& layer")
        body = upload[start:upload.index("\n}\n", start)]
        self.assertIn("layer.mips.front()", body)
        self.assertIn("image->resize(", body)
        self.assertIn("image->generate_mipmaps()", body)
        shaders = (ROOT / "apps/viewer/src/land_look_shaders.hpp").read_text(encoding="utf-8")
        self.assertIn("uniform sampler2DArray eawr_layers : filter_linear_mipmap", shaders)


if __name__ == "__main__":
    unittest.main()
