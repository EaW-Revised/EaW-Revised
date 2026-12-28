"""#6802: a land map whose sky is a star-tile dome draws it.

A star-tile sky model carries its tile in a MeshGloss-family surface, not a
Skydome.fx one. The land sky path used to build a dome for Skydome.fx only, so
such a sky was skipped and the map showed the flat clear colour in every
direction.

The structural half runs everywhere and reads only the committed synthetic
fixture. The graphical half is opt-in (EAWR_GODOT_VIEWER_RUNTIME_TEST and
EAWR_GODOT_EXECUTABLE, plus Pillow): it runs the fixture map and expects the
dome to be reported drawn, with every surface of the sky model accounted for,
and the dome's light and dark texels above the terrain in the overview, whose
camera looks down through the open underside of the dome. The map mode's own
evidence check compares pixels with the capture's corner, so the fixture's
texture is a light/dark checker.

#6811: the same sky model may carry its tile in a MeshAdditive surface that is
not a sun bone (MeshAdditive.fx / .fxo). The land sky draws it through the
space route's own additive policy (apps/viewer/src/sky_additive.hpp), not a
copy: the structural half pins that sharing, the graphical half runs the
additive fixture and expects the dome reported drawn with nothing skipped.

A Skydome.fx dome (docs/behaviour/land-sky-dome.md) fades its clouds by the vertex alpha, takes the scene light and
scrolls its cloud layer. Its fixture and cases are in cloud_sky_cases.py.

The ground's texture seams (docs/behaviour/land-ground-layers.md) are in ground_layer_cases.py.
"""

from __future__ import annotations

import os
import pathlib
import struct
import sys
import tempfile
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/presentation/renderer"))
from horizon_cases import HorizonSkyDepth  # noqa: E402,F401
from cloud_sky_cases import CloudSkyGraphical, CloudSkyStructure  # noqa: E402,F401
from ground_layer_cases import GroundLayerGraphical, GroundLayerStructure  # noqa: E402,F401

sys.path.insert(0, str(ROOT / "tests/assets/fixtures"))
import star_sky_fixture as fixture  # noqa: E402

sys.path.insert(0, str(ROOT / "tools/common"))
import eawr_python_helpers as python_helpers  # noqa: E402


def run_viewer(root: pathlib.Path, report: pathlib.Path, capture: pathlib.Path, *extra: str):
    command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(ROOT / "apps/viewer/project"), "--",
               "--eawr-map", fixture.MAP_LOGICAL_PATH, "--eawr-game-root", str(root),
               "--eawr-report", str(report), "--eawr-capture", str(capture), *extra]
    result = python_helpers.run_viewer(command, cwd=ROOT, timeout=300)
    assert report.is_file(), result.stdout
    return result.returncode, python_helpers.read_json(report), result.stdout


class StarSkyStructure(unittest.TestCase):
    def test_fixture_names_a_tile_surface_that_is_not_skydome_fx(self):
        model = fixture.alo_bytes()
        self.assertIn(fixture.SKY_SHADER.encode() + b"\0", model)
        self.assertNotIn(b"Skydome.fx", model)
        for name in (b"Emissive\0", b"Diffuse\0", b"Specular\0", b"BaseTexture\0"):
            self.assertIn(name, model)
        self.assertIn(struct.pack("<4f", *fixture.EMISSIVE), model)

    def test_fixture_texture_is_a_light_and_dark_checker(self):
        texels = fixture.sky_dds_bytes()[128:]
        self.assertEqual(len(texels), 4 * 4 * 4)
        self.assertEqual({texels[i:i + 4] for i in range(0, len(texels), 4)},
                         {bytes(fixture.SKY_RGBA), bytes(fixture.SKY_DARK_RGBA)})

    def test_additive_fixture_names_a_non_sun_meshadditive_surface(self):
        model = fixture.alo_bytes(additive=True)
        self.assertIn(fixture.ADDITIVE_SHADER.encode() + b"\0", model)
        self.assertNotIn(fixture.SKY_SHADER.encode(), model)
        for name in (b"Color\0", b"UVScrollRate\0", b"BaseTexture\0"):
            self.assertIn(name, model)
        self.assertNotIn(b"Emissive\0", model)
        # No billboard connection: the surface hangs off a plain root bone.
        self.assertNotIn(b"sun", model.lower())
        self.assertLess(len(fixture.alo_bytes(additive=True, one_side=True)), len(model), "one wall of the box")

    def test_land_sky_shares_the_space_additive_policy(self):
        land = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        shared = (ROOT / "apps/viewer/src/sky_additive.hpp").read_text(encoding="utf-8")
        space = (ROOT / "apps/viewer/src/space_environment_surfaces.cpp").read_text(encoding="utf-8")
        # One program choice and one binding set, used by both routes.
        for token in ("sky_additive::additive_sky_program(", "sky_additive::meshadditive_bindings(",
                      "space::meshadditive_default_inputs()", "sky_additive::is_additive_sky_route("):
            self.assertIn(token, land)
        self.assertIn("sky_additive::additive_sky_program(", space)
        self.assertIn('constexpr std::string_view meshadditive_sky_shader = R"GODOT(', shared)
        # The land route holds no second copy of the arithmetic.
        self.assertNotIn("eawr_scrolled_uv", land)
        self.assertNotIn("UVScrollRate.xy", land)
        # LWD-25: like dome_shader, only the cameras of the sky cube take the quarter turn back.
        self.assertIn(f"if (CAMERA_VISIBLE_LAYERS == {1 << 19}u) VERTEX = vec3(-VERTEX.z, VERTEX.y, VERTEX.x);", land)
        # A classification the space route refuses, or a billboard bone, is not drawn as a dome.
        self.assertIn("surface.problem.empty() && surface.billboard == 0", land)

    def test_fixture_map_names_the_sky_as_environment_primary(self):
        self.assertIn(fixture.SKY_OBJECT.encode() + b"\0", fixture.ted_bytes())
        self.assertIn(fixture.SKY_MODEL, fixture.objects_xml())


@unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_GODOT_EXECUTABLE"),
                     "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_GODOT_EXECUTABLE to run the star sky")
class StarSkyGraphical(unittest.TestCase):
    def test_tile_dome_is_built_and_drawn(self):
        from PIL import Image

        with tempfile.TemporaryDirectory(prefix="eawr-map-star-sky-") as temporary:
            path = pathlib.Path(temporary)
            root = fixture.write_fixture_root(path / "game")
            capture = path / "overview.png"
            code, report, output = run_viewer(root, path / "overview.json", capture, "--eawr-map-view", "overview")
            self.assertEqual(code, 0, report.get("failure") or output)
            self.assertGreaterEqual(report["evidence"]["outside_footprint_coverage"], 0.10)
            sky = report["skydome"]
            self.assertEqual(sky["object_id"], fixture.SKY_OBJECT)
            self.assertEqual(sky["status"], "drawn", sky)
            self.assertTrue(sky["drawn"])
            self.assertEqual(sky["dome_surfaces"], 1)
            self.assertEqual(sky["skipped"], [], "the tile surface is accounted for, not skipped")

            # Above the terrain footprint the capture is the dome: the texture's
            # light and dark texels, filtered, not the flat clear colour.
            image = Image.open(capture).convert("RGB")
            band = image.crop((0, 0, image.width, image.height // 8))
            blue = list(band.tobytes()[2::3])
            self.assertGreaterEqual(max(blue), 200, "the dome's light texels show above the terrain")
            self.assertLessEqual(min(blue), 90, "the dome's dark texels show above the terrain")

    def test_dome_factor_multiplies_the_stored_texel(self):
        """MGL-07: Emissive 0.3 shows every dome pixel at 0.6 of its stored value with Emissive 0.5 (factor 1)."""
        from PIL import Image, ImageChops

        bands = {}
        with tempfile.TemporaryDirectory(prefix="eawr-map-star-factor-") as temporary:
            for emissive in (0.5, 0.3):
                path = pathlib.Path(temporary) / str(emissive)
                path.mkdir()
                with mock.patch.object(fixture, "EMISSIVE", (emissive, emissive, emissive, 1.0)):
                    root = fixture.write_fixture_root(path / "game")
                capture = path / "overview.png"
                code, report, output = run_viewer(root, path / "overview.json", capture, "--eawr-map-view", "overview")
                self.assertEqual(code, 0, report.get("failure") or output)
                image = Image.open(capture).convert("RGB")
                bands[emissive] = image.crop((0, 0, image.width, image.height // 8))
        # The texture filter mixes light and dark texels, so the picture with factor 1 is the reference. In linear
        # colour the factor would be about 0.79 and the light pixels more than 20 levels brighter.
        self.assertGreaterEqual(min(high for _, high in bands[0.5].getextrema()), 150)
        expected = bands[0.5].point([round(0.6 * value) for value in range(256)] * 3)
        difference = ImageChops.difference(bands[0.3], expected)
        self.assertLessEqual(max(high for _, high in difference.getextrema()), 2, difference.getextrema())

    def test_land_sky_cube_is_captured_from_the_dome(self):
        """#8643: the reflective hulls' sky cube is the dome seen from the origin, six 128-texel faces in a 3 x 2 atlas."""
        from PIL import Image

        with tempfile.TemporaryDirectory(prefix="eawr-map-sky-cube-") as temporary:
            path = pathlib.Path(temporary)
            root = fixture.write_fixture_root(path / "game")
            code, report, output = run_viewer(root, path / "overview.json", path / "overview.png",
                                              "--eawr-map-view", "overview")
            self.assertEqual(code, 0, report.get("failure") or output)
            sky = report["skydome"]
            self.assertEqual(sky["status"], "drawn", sky)
            self.assertEqual(sky["sky_cube"], "captured", sky)
            # One frame for six faces: the setup time is reported (PF F1) and stays a small bounded cost.
            self.assertGreater(sky["sky_cube_capture_ms"], 0.0, sky)
            self.assertLess(sky["sky_cube_capture_ms"], 2000.0, "the capture is a one-off setup cost, not a stall")
            means = sky["sky_cube_face_means"]
            self.assertEqual(len(means), 6)
            self.assertGreater(max(max(face) for face in means), 0.2, "the dome's texels reach the cube")
            atlas = Image.open(path / "overview.sky-cube.png").convert("RGB")
            self.assertEqual(atlas.size, (384, 256))
            blue = list(atlas.tobytes()[2::3])
            self.assertGreaterEqual(max(blue), 180, "light dome texels are in the cube")
            self.assertLessEqual(min(blue), 110, "dark dome texels are in the cube")

    @unittest.skipUnless(os.environ.get("EAWR_EAW_GAME_ROOT"), "requires installed FoC data")
    def test_the_moon_stands_in_the_sky_cube_toward_the_light(self):
        """LWD-25: the water of Kamino mirrors the moon, a surface added onto the dome in the direction of light 0."""
        from PIL import Image

        with tempfile.TemporaryDirectory(prefix="eawr-map-moon-cube-") as temporary:
            path = pathlib.Path(temporary)
            command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(ROOT / "apps/viewer/project"), "--",
                       "--eawr-map", "data/art/maps/_land_planet_kamino_01.ted", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
                       "--eawr-map-view", "tactical", "--eawr-map-target", "2900,500", "--eawr-map-zoom", "1",
                       "--eawr-environment", "map", "--eawr-lighting", "sh",
                       "--eawr-report", str(path / "moon.json"), "--eawr-capture", str(path / "moon.png")]
            result = python_helpers.run_viewer(command, cwd=ROOT, timeout=300)
            self.assertTrue((path / "moon.json").is_file(), result.stdout)
            report = python_helpers.read_json(path / "moon.json")
            self.assertEqual(report["skydome"]["sky_cube"], "captured", report["skydome"])
            self.assertEqual(report["skydome"]["sun_surfaces"], 1)
            x, y, z = report["lighting"]["toward_light_render_basis"]
            self.assertGreater(y, max(abs(x), abs(z)), "the moon stands on the face that looks up")
            # That face looks along +y with +z as its up, so its right is +x (legacy/sky_cube.hpp).
            column, row = 256 + round(64 * (1 + x / y)), round(64 * (1 - z / y))
            patch = Image.open(path / "moon.sky-cube.png").convert("RGB").crop((column - 2, row - 2, column + 2, row + 2)).tobytes()
            self.assertGreaterEqual(min(patch), 180, "the middle of the moon")

    def test_additive_tile_dome_is_built_and_drawn(self):
        with tempfile.TemporaryDirectory(prefix="eawr-map-additive-sky-") as temporary:
            path = pathlib.Path(temporary)
            root = fixture.write_fixture_root(path / "game", additive=True)
            capture = path / "overview.png"
            code, report, output = run_viewer(root, path / "overview.json", capture, "--eawr-map-view", "overview")
            self.assertEqual(code, 0, report.get("failure") or output)
            self.assertGreaterEqual(report["evidence"]["outside_footprint_coverage"], 0.10)
            sky = report["skydome"]
            self.assertEqual(sky["object_id"], fixture.SKY_OBJECT)
            self.assertEqual(sky["status"], "drawn", sky)
            self.assertTrue(sky["drawn"])
            self.assertEqual(sky["dome_surfaces"], 1)
            self.assertEqual(sky["sun_surfaces"], 0)
            self.assertEqual(sky["skipped"], [], "the additive surface is accounted for, not skipped")

    def test_an_additive_dome_stands_unturned_in_the_sky_cube(self):
        """LWD-25: an additive layer takes the same way into the cube as the dome below it, else the two are 90 degrees apart."""
        from PIL import Image

        with tempfile.TemporaryDirectory(prefix="eawr-map-additive-cube-") as temporary:
            path = pathlib.Path(temporary)
            root = fixture.write_fixture_root(path / "game", additive=True, one_side=True)
            # Most of this sky is empty, so the viewer's own check of the picture may refuse the run; the cube counts here.
            _, report, output = run_viewer(root, path / "side.json", path / "side.png", "--eawr-map-view", "overview")
            self.assertEqual(report["skydome"]["sky_cube"], "captured", output)
            self.assertEqual(report["skydome"]["skipped"], [])
            atlas = Image.open(path / "side.sky-cube.png").convert("RGB")
            # The wall on the model's +X side: the face along render +x (0), not the one along -z (5) where the map draws it.
            lit = {}
            for face in range(6):
                x, y = 128 * (face % 3), 128 * (face // 3)
                lit[face] = max(atlas.crop((x + 24, y + 24, x + 104, y + 60)).tobytes()[2::3])
            self.assertGreaterEqual(lit[0], 180, lit)
            for face in (1, 2, 4, 5):
                self.assertLessEqual(lit[face], 60, lit)


if __name__ == "__main__":
    unittest.main()
