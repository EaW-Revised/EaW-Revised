"""WGP-02b distance fade: the rendered galactic runs report what each model object received.

The contract half reads the sources; the run half checks viewer reports of a real Remake run (set EAWR_DISTANCE_FADE_REPORTS to a
directory holding overview.json, zoom_core.json and zoom_rim.json from one galactic run at the three camera poses)."""
import json
import os
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
BACKDROP = "Galaxy_Core_Art_Model_Web_Way"


def entries(path):
    return json.loads(pathlib.Path(path).read_text(encoding="utf-8"))["distance_fade"]


class DistanceFadeSourceContract(unittest.TestCase):
    def test_additive_and_shield_scale_the_light_scale_over_the_tint(self):
        scene = (ROOT / "apps/viewer/src/galactic/galactic_scene.cpp").read_text(encoding="utf-8")
        body = scene.split("void GalacticMode::State::apply_distance_fade()", 1)[1].split("bool GalacticMode::State::build_overlay()", 1)[0]
        self.assertIn("selection_cursor.tint", body)
        self.assertIn("tint[0] * fade", body)
        self.assertIn("set_light_scale(piece->second, entry.light_scale)", body)
        self.assertIn("set_distance_fade(piece->second, fade)", body)
        self.assertIn("parts.push_back(piece->second);", body)
        self.assertIn("set_object_opacity(parts, fade);", body)
        self.assertNotIn("{fade, fade, fade}", body)

    def test_no_layer_or_shader_family_is_exempt_from_the_fade(self):
        header = (ROOT / "apps/viewer/src/galactic/distance_fade.hpp").read_text(encoding="utf-8")
        self.assertNotIn("unaffected", header)
        self.assertIn("DistanceFadeSurface::shield", header)

    def test_shield_program_takes_the_fade_through_its_own_channel(self):
        shield = (ROOT / "src/presentation/godot/legacy/mesh_shield.hpp").read_text(encoding="utf-8")
        self.assertIn("instance uniform float eawr_distance_fade", shield)
        self.assertIn("eawr_vertex_color * eawr_distance_fade", shield)

    def test_first_pass_blends_over_black(self):
        layers = (ROOT / "apps/viewer/src/galactic/galactic_layers.cpp").read_text(encoding="utf-8")
        self.assertIn("black->set_color(Color(0.0F, 0.0F, 0.0F, 1.0F))", layers)


@unittest.skipUnless(os.environ.get("EAWR_DISTANCE_FADE_REPORTS"), "set EAWR_DISTANCE_FADE_REPORTS to the three pose reports")
class DistanceFadeRenderedRun(unittest.TestCase):
    def setUp(self):
        base = pathlib.Path(os.environ["EAWR_DISTANCE_FADE_REPORTS"])
        self.overview = entries(base / "overview.json")
        self.core = entries(base / "zoom_core.json")
        self.rim = entries(base / "zoom_rim.json")

    @staticmethod
    def backdrop(rows):
        found = [row for row in rows if BACKDROP.lower() in row["model"].lower() or row["layer"] != 0 and row["fade"] < 1.0]
        return found

    def test_world_layer_planets_and_ships_are_unchanged_at_overview(self):
        world = [row for row in self.overview if row["layer"] == 0]
        self.assertTrue(world)
        for row in world:
            self.assertEqual(row["fade"], 1.0, row)
            self.assertEqual(row["light_scale"][:3], [1.0, 1.0, 1.0] if row["light_scale"][0] == 1.0 else row["light_scale"], row)

    def test_only_the_galaxy_backdrop_is_faded_at_the_normal_poses(self):
        for rows in (self.overview, self.core, self.rim):
            faded = [row["model"] for row in rows if row["fade"] < 1.0]
            self.assertEqual(faded, ["data/art/models/w_galaxy00.alo"], faded)

    def test_the_backdrop_fades_by_pose_and_takes_both_surface_paths(self):
        for rows in (self.overview, self.core, self.rim):
            self.assertTrue(any(row["layer"] != 0 for row in rows), "the backdrop layers report entries")
        faded = lambda rows: min(row["fade"] for row in rows if row["layer"] != 0)
        self.assertGreaterEqual(faded(self.overview), 0.3)
        self.assertLess(faded(self.overview), 0.7)
        self.assertLess(faded(self.core), 0.2)
        self.assertGreater(faded(self.rim), faded(self.core))
        backdrop = [row for row in self.core if row["layer"] != 0 and row["fade"] < 0.2]
        self.assertTrue(any(row["shield_surfaces"] > 0 for row in backdrop), "the grid takes the shield channel")
        self.assertTrue(any(row["additive_surfaces"] > 0 for row in backdrop), "additive/shield surfaces take the light scale")
        self.assertTrue(any(row["alpha_surfaces"] > 0 for row in backdrop), "blended/opaque surfaces take the unit opacity")
        for row in backdrop:
            self.assertAlmostEqual(row["light_scale"][0], row["fade"], places=5)

    def test_the_selection_cursor_keeps_its_faction_tint(self):
        base = pathlib.Path(os.environ["EAWR_DISTANCE_FADE_REPORTS"])
        report = json.loads((base / "overview.json").read_text(encoding="utf-8"))
        cursor = report["selection_cursor"]
        self.assertTrue(cursor["shown"], cursor)
        self.assertTrue(any(channel < 1.0 for channel in cursor["tint"]), "the faction tint is not white")
        row = next(row for row in self.overview if row["model"] == cursor["model"])
        self.assertGreater(row["additive_surfaces"], 0)
        for scale, tint in zip(row["light_scale"], cursor["tint"]):
            self.assertAlmostEqual(scale, tint * row["fade"], places=5)
        # The value the rendering server holds for the cursor's additive piece, not the report's own sum.
        for uploaded, tint in zip(row["uploaded_additive_light_scale"], cursor["tint"]):
            self.assertAlmostEqual(uploaded, tint * row["fade"], places=4)

    def test_the_uploaded_instance_parameters_carry_the_fade_on_each_path(self):
        for rows in (self.core, self.rim):
            backdrop = next(row for row in rows if row["model"] == "data/art/models/w_galaxy00.alo")
            fade = backdrop["fade"]
            # additive: tint (white) x fade on the light scale
            for uploaded in backdrop["uploaded_additive_light_scale"]:
                self.assertAlmostEqual(uploaded, fade, places=4)
            # shield: the fade on its own channel
            self.assertAlmostEqual(backdrop["uploaded_shield_fade"], fade, places=4)
            # (the shield program declares no light-scale uniform, so the server holds no value for it: see the source contract)
            # blended/opaque: the unit opacity
            self.assertAlmostEqual(backdrop["uploaded_alpha_opacity"], fade, places=4)


if __name__ == "__main__":
    unittest.main()
