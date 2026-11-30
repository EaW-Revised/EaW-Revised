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
        self.assertIn("skydome_sky_shader", branch)
        self.assertIn('"eawr_diffuse"', branch)
        self.assertIn('declared.emplace_back("BaseTexture", surface.base_texture)', branch)

    def test_additive_emissive_uses_the_additive_adapter_and_stays_labelled(self):
        self.assertRegex(self.plan, r'ieq\(surface\.shader, "MeshAdditiveEmissive\.fx"\)[^;]*"MeshAdditive\.fx"')
        self.assertIn("Approximated, unverified", self.plan)
        self.assertIn("WGP-02a", self.plan)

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


if __name__ == "__main__":
    unittest.main()
