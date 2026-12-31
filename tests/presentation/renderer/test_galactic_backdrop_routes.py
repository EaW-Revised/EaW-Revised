"""Routing of a galaxy model's backdrop surfaces (WGP-02a).

Source contracts: the galactic scene sends a Skydome.fx surface to the shared sky shader and a MeshAdditiveEmissive.fx
surface to the additive adapter, orders only the star sphere behind its layer, and notes a surface it cannot draw only on a
layer (non-world) model. The GPU proof is the rig scene report (the star sphere and the disc must be `drawn`).
"""

import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
SRC = ROOT / "apps/viewer/src"


def text(path):
    return (SRC / path).read_text(encoding="utf-8").replace("\r\n", "\n")


class GalacticBackdropRoutes(unittest.TestCase):
    def setUp(self):
        self.scene = text("galactic/galactic_scene.cpp")
        start = self.scene.index("SurfaceMaterial plan_surface_material(")
        self.plan = self.scene[start:self.scene.index("\n}\n", start)]

    def test_skydome_goes_to_the_shared_sky_shader_before_the_legacy_lookup(self):
        sky = self.plan.index("SceneRoute::skydome")
        legacy = self.plan.index("find_legacy_selector(")
        self.assertLess(sky, legacy)
        branch = self.plan[sky:legacy]
        # The galaxy keeps the plain unlit program, also for a surface that names a CloudTexture.
        self.assertIn("skydome_sky_shader", branch)
        self.assertNotIn("bind_skydome", self.scene)
        self.assertIn('"eawr_diffuse"', branch)
        self.assertIn('declared.emplace_back("BaseTexture", surface.base_texture)', branch)

    def test_additive_emissive_uses_the_additive_adapter_and_stays_labelled(self):
        self.assertRegex(self.plan, r'assets::same_effect\(surface\.shader, "MeshAdditiveEmissive\.fx"\)[^;]*"MeshAdditive\.fx"')
        self.assertIn("Approximated, unverified", self.plan)
        self.assertIn("WGP-02a", self.plan)

    def test_a_mounted_aldefault_is_drawn_by_its_adapter(self):
        # CEM-30: only without the file is the name a missing effect, which gets the placeholder.
        self.assertRegex(self.plan, r"al_default::family\.program\s*&& \(defaults\.mounted == nullptr \|\| "
                                    r"missing_effect\(\*defaults\.mounted, surface\.shader\)\)\) selector = nullptr;")
        self.assertIn("!missing_effect(filesystem, surface.shader)) return std::nullopt;", self.scene)
        # The checked version of the mounted file decides the form, as in battle (CEM-17, CEM-33).
        self.assertIn("scene::mounted_effect_alias(*defaults.mounted, surface.shader)", self.plan)

    def test_only_the_star_sphere_is_ordered_behind_its_layer(self):
        match = re.search(r"if \(surface\.route == space::SceneRoute::skydome\) \{.*?set_material_priority\(item\.asset, -128\)",
                          self.scene, re.S)
        self.assertIsNotNone(match)
        self.assertEqual(self.scene.count("set_material_priority("), 1)

    def test_skipped_surfaces_are_noted_only_on_layer_models(self):
        self.assertEqual(self.scene.count("if (upload.layer != 0)"), 2)
        self.assertIn("surface_skipped_note(", self.scene)
        self.assertIn("surface_part_skipped_note(", self.scene)

    def test_the_sky_shader_is_shared_not_copied(self):
        shared = text("sky_dome_shader.hpp")
        internal = text("space_environment_internal.hpp")
        self.assertIn("skydome_sky_shader", shared)
        self.assertIn('#include "sky_dome_shader.hpp"', internal)
        self.assertNotIn("constexpr std::string_view skydome_sky_shader", internal)
        self.assertIn('#include "../sky_dome_shader.hpp"', self.scene)
        self.assertIn("bind_skydome(material, surface)", text("space_environment_surfaces.cpp"))

    def test_the_cloud_sky_follows_the_compiled_effect(self):
        shared = text("sky_dome_shader.hpp")
        plain, cloud = shared.split("skydome_cloud_shader = ", 1)
        # A sky without a CloudTexture keeps its unlit program: no light, clock or second layer reaches it.
        for name in ("eawr_sph_", "eawr_light_", "eawr_effect_time", "COLOR"):
            self.assertNotIn(name, plain[plain.index("R\"GODOT("):plain.index(")GODOT\"")])
        self.assertIn("-normalize(mat3(MODEL_MATRIX) * NORMAL)", cloud)
        # SKD-02: sun and ambient reach the sky, the two fill lights do not.
        self.assertIn("vec3 irradiance = eawr_light_ambient + vec3(", cloud)
        for channel in "rgb":
            self.assertIn(f"dot(facing, eawr_sph_{channel} * facing) - dot(facing, eawr_sph_fill_{channel} * facing)", cloud)
        self.assertIn("clamp(irradiance * COLOR.rgb + Emissive.rgb, 0.0, 1.0) : vec3(0.5)", cloud)
        self.assertIn("vec2(UV.x + eawr_effect_time * CloudScrollRate, UV.y) * CloudScale", cloud)
        self.assertIn("cloud.a * eawr_cloud_weight", cloud)
        self.assertIn("clamp(2.0 * layers * eawr_tint, 0.0, 1.0)", cloud)

    def test_a_missing_cloud_file_keeps_the_sky(self):
        self.assertIn("is_skydome_cloud(surface, binding)", text("space_environment_surfaces.cpp"))


if __name__ == "__main__":
    unittest.main()
