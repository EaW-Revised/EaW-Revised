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

    def test_own_steps_of_the_plane_keep_the_order_the_depth_and_the_fog_of_war(self):
        # Every step, ice and lava included, stays in the blended pass at the water's place, writes depth and goes through the
        # same upload that adds the fog of war and the distance fog, so units, silhouettes and tracks in the water keep their order.
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        material = look[look.index("WaterMaterial water_material("):look.index("core::Result<WaterComposition> compose_water(")]
        self.assertIn("unshaded, cull_disabled, depth_draw_always, blend_mix;", material)
        self.assertIn("std::move(water.bindings), water_priority, water.textures)", look)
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

    def test_the_default_draws_ice_and_lava_by_their_rules_and_water_with_a_soft_shore(self):
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        compose = look[look.index("core::Result<WaterComposition> compose_water("):]
        self.assertIn("WaterLook look = wanted != WaterLook::standard ? wanted : WaterLook::soft_shore;", compose)
        self.assertIn('case WaterLook::stand_in: break;', look)  # still there to choose: "stand-in"
        types = (ROOT / "apps/viewer/src/map_mode_types.hpp").read_text(encoding="utf-8")
        self.assertIn("water_look{land_look::WaterLook::standard}", types)

    def test_a_refused_program_falls_back_to_the_sheet_with_a_note(self):
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        compose = look[look.index("core::Result<WaterComposition> compose_water("):]
        refused = compose[compose.index("result.refused = "):]
        self.assertLess(refused.index("look = WaterLook::stand_in;"), refused.index("if (result.plane && look == WaterLook::stand_in)"))
        ready = (ROOT / "apps/viewer/src/map_mode_ready.cpp").read_text(encoding="utf-8")
        note = ready[ready.index("if (!state.water.refused.empty())"):]
        self.assertIn("EAWR-LOAD-1243", note[:note.index("publish_viewer_load_notes(")])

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
