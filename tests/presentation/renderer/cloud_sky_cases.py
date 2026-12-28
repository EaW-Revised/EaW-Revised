"""A land map whose sky is a Skydome.fx dome with a cloud layer (docs/behaviour/land-sky-dome.md): fixture and cases.

The fixture is wholly original and synthetic. It is the star sky fixture's map (tests/assets/fixtures/star_sky_fixture.py)
with another sky model: rings of vertices around the eye from the zenith to 30 degrees below the horizon, the shape of a dome
with a skirt. The vertex alpha is 1 down to 5 degrees above the horizon and ``low_alpha`` from 5 degrees below it. The base
texture has a constant green and no red, the cloud texture only red, so green measures the base layer and red the cloud layer.

The graphical cases read the sky-cube atlas, a picture of the dome alone in known directions. test_map_star_sky.py runs them.
"""

from __future__ import annotations

import math
import os
import pathlib
import struct
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/assets/fixtures"))
import scene_fixture as base  # noqa: E402
import star_sky_fixture as star  # noqa: E402

sys.path.insert(0, str(ROOT / "tools/common"))
import eawr_python_helpers as python_helpers  # noqa: E402

SHADER = "Skydome.fx"
CLOUD_TEXTURE = "eawr_cloud_sky_layer.dds"
BASE_GREEN = 200
CLOUD_RED = 200
# (elevation in degrees, high part of the dome)
RINGS = ((90.0, True), (60.0, True), (30.0, True), (5.0, True), (-5.0, False), (-30.0, False))
SEGMENTS = 32


def _scalar(name: str, value: float) -> bytes:
    return base._chunk(0x10103, base._mini(1, base._cstring(name)) + base._mini(2, struct.pack("<f", value)))


def _texture(name: str, value: str) -> bytes:
    return base._chunk(0x10105, base._mini(1, base._cstring(name)) + base._mini(2, base._cstring(value)))


def _vertex(position, normal, uv, colour) -> bytes:
    data = bytearray(base._vertex(position, normal, uv))
    data[80:96] = struct.pack("<4f", *colour)
    return bytes(data)


def alo_bytes(low_alpha: float, vertex_rgb: float, emissive: float, scale: float, scroll: float, one_side: bool = False,
              raised: float = 0.0, shader: str = SHADER) -> bytes:
    vertices, indices = [], []
    for elevation, high in RINGS:
        for segment in range(SEGMENTS + 1):
            azimuth = 2.0 * math.pi * segment / SEGMENTS
            flat, up = math.cos(math.radians(elevation)), math.sin(math.radians(elevation))
            direction = (flat * math.cos(azimuth), flat * math.sin(azimuth), up)
            vertices.append(_vertex([1000.0 * axis for axis in direction], [-axis for axis in direction],
                                    (4.0 * segment / SEGMENTS, elevation / 45.0),
                                    (vertex_rgb, vertex_rgb, vertex_rgb,
                                     0.0 if one_side and math.cos(azimuth) < 0.5 else 1.0 if high else low_alpha)))
    row = SEGMENTS + 1
    for ring in range(len(RINGS) - 1):
        for segment in range(SEGMENTS):
            a, b = ring * row + segment, (ring + 1) * row + segment
            indices += [a, b, a + 1, a + 1, b, b + 1]
    parameters = (base._chunk(0x10101, base._cstring(shader)) + star._vector4("Emissive", (emissive, emissive, emissive, 0.0))
                  + _scalar("CloudScrollRate", scroll) + _scalar("CloudScale", scale)
                  + _texture("BaseTexture", "eawr_star_sky_tile.tga") + _texture("CloudTexture", "eawr_cloud_sky_layer.tga"))
    geometry = (base._chunk(0x10001, struct.pack("<II", len(vertices), len(indices) // 3))
                + base._chunk(0x10002, base._cstring("alD3dVertNU2C")) + base._chunk(0x10007, b"".join(vertices))
                + base._chunk(0x10004, struct.pack(f"<{len(indices)}H", *indices)))
    info = struct.pack("<I3f3fIII", 1, -1000.0, -1000.0, -500.0, 1000.0, 1000.0, 1000.0, 0, 0, 0)
    mesh = (base._chunk(0x401, base._cstring("Dome")) + base._chunk(0x402, info)
            + base._chunk(0x10100, parameters, True) + base._chunk(0x10000, geometry, True))
    # The star sky model's one-bone skeleton and its connections, around this mesh.
    donor, result, offset = star.alo_bytes(), b"", 0
    while offset < len(donor):
        kind, word = struct.unpack_from("<II", donor, offset)
        end = offset + 8 + (word & 0x7FFFFFFF)
        part = donor[offset:end]
        if kind == 0x200:  # the root bone's height is the last of its twelve transform floats
            flat = struct.pack("<12f", 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0)
            assert part.count(flat) == 1
            part = part.replace(flat, flat[:44] + struct.pack("<f", raised))
        result += base._chunk(0x400, mesh, True) if kind == 0x400 else part
        offset = end
    return result


def _checker(first, second) -> bytes:
    texels = [first if (x + y) % 2 == 0 else second for y in range(4) for x in range(4)]
    return base.dds_bytes(first)[:128] + b"".join(bytes(texel) for texel in texels)


def write_fixture_root(root: pathlib.Path, *, low_alpha: float = 0.0, vertex_rgb: float = 0.0, emissive: float = 0.5,
                       scale: float = 4.0, scroll: float = 0.0, broken_clouds: bool = False,
                       one_side: bool = False, raised: float = 0.0, shader: str = SHADER) -> pathlib.Path:
    """``broken_clouds`` puts holes in the cloud layer, so a moving layer changes the picture. ``one_side`` keeps the clouds
    around the model's +X axis only, so the picture shows which way the dome is turned.
    ``raised`` lifts the dome's bone above the eye. ``shader`` is the effect name the model stores."""
    star.write_fixture_root(root)
    data = root / "GameData" / "Data"
    (data / "Art" / "Models" / star.SKY_MODEL).write_bytes(
        alo_bytes(low_alpha, vertex_rgb, emissive, scale, scroll, one_side, raised, shader))
    # Blue only makes the dome uneven, which the map mode's own evidence needs.
    (data / "Art" / "Textures" / star.SKY_TEXTURE).write_bytes(_checker((0, BASE_GREEN, 0, 255), (0, BASE_GREEN, 160, 255)))
    cloud = (CLOUD_RED, 0, 0, 255)
    (data / "Art" / "Textures" / CLOUD_TEXTURE).write_bytes(_checker(cloud, (CLOUD_RED, 0, 0, 0) if broken_clouds else cloud))
    base.write_effect_presence(data, (SHADER,))
    return root


def run_viewer(root: pathlib.Path, report: pathlib.Path, capture: pathlib.Path, *extra: str):
    command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(ROOT / "apps/viewer/project"), "--",
               "--eawr-map", star.MAP_LOGICAL_PATH, "--eawr-game-root", str(root),
               "--eawr-report", str(report), "--eawr-capture", str(capture), *extra]
    result = python_helpers.run_viewer(command, cwd=ROOT, timeout=300)
    assert report.is_file(), result.stdout
    return result.returncode, python_helpers.read_json(report), result.stdout


class CloudSkyStructure(unittest.TestCase):
    def test_the_dome_program_follows_the_effect_rules(self):
        shaders = (ROOT / "apps/viewer/src/land_look_shaders.hpp").read_text(encoding="utf-8")
        dome = shaders[shaders.index("dome_shader = "):shaders.index("sun_shader = ")]
        self.assertIn("vec4(-normalize(NORMAL), 1.0)", dome)
        self.assertIn("clamp(irradiance * COLOR.rgb + eawr_sky_emissive.rgb, 0.0, 1.0) : vec3(0.5)", dome)
        self.assertIn("vec2(UV.x + eawr_effect_time * eawr_sky.z, UV.y) * eawr_sky.y", dome)
        self.assertIn("cloud.a * eawr_cloud_weight", dome)
        self.assertNotIn(" TIME", dome, "the clouds follow the scene's effect clock, which a fixed capture holds")
        # LWD-25: only the cameras of the sky cube, which see the sky layer alone, take the quarter turn back.
        renderer = (ROOT / "src/presentation/godot/renderer_materials.cpp").read_text(encoding="utf-8")
        self.assertIn("sky_layer = 1U << 19U;", renderer)
        self.assertIn("camera_set_cull_mask(cameras[face], sky_layer);", renderer)
        self.assertIn(f"if (CAMERA_VISIBLE_LAYERS == {1 << 19}u) {{", dome)

    def test_the_mirrored_fill_is_drawn_before_the_authored_dome(self):
        land = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        self.assertLess(land.index("authored[index] + count"),
                        land.index("surface.indices.insert(surface.indices.end(), authored.begin(), authored.end())"))

    def test_fixture_names_a_cloud_layer_with_vertex_colours(self):
        model = alo_bytes(0.0, 0.0, 0.5, 4.0, 0.0)
        for name in (b"Skydome.fx\0", b"CloudTexture\0", b"CloudScale\0", b"CloudScrollRate\0", b"alD3dVertNU2C\0"):
            self.assertIn(name, model)


@unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_GODOT_EXECUTABLE"),
                     "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_GODOT_EXECUTABLE to run the cloud sky")
class CloudSkyGraphical(unittest.TestCase):
    LIT = ("--eawr-environment", "map", "--eawr-lighting", "sh")

    def run_sky(self, name: str, *extra: str, **sky):
        temporary = tempfile.TemporaryDirectory(prefix=f"eawr-map-cloud-sky-{name}-")
        self.addCleanup(temporary.cleanup)
        path = pathlib.Path(temporary.name)
        root = write_fixture_root(path / "game", **sky)
        code, report, output = run_viewer(root, path / f"{name}.json", path / f"{name}.png",
                                          "--eawr-map-view", "overview", *extra)
        self.assertEqual(code, 0, report.get("failure") or output)
        self.assertEqual(report["skydome"]["status"], "drawn", report["skydome"])
        self.assertEqual(report["skydome"]["skipped"], [])
        self.assertEqual(report["skydome"]["sky_cube"], "captured", report["skydome"])
        return report, path / f"{name}.png", path / f"{name}.sky-cube.png"

    def dome(self, atlas: pathlib.Path, elevation: float, face: int = 0):
        """The dome's stored colour at an elevation; a cube face reaches 45 degrees each way. The side faces look along render
        +x (0), -x (1), +z (4) and -z (5)."""
        from PIL import Image

        if elevation == -90.0:
            x, y = 64, 128 + 64  # the face that looks straight down
        else:
            x, y = 64, round(64 - 64 * math.tan(math.radians(elevation)))
            x, y = x + 128 * (face % 3), y + 128 * (face // 3)
        patch = Image.open(atlas).convert("RGB").crop((x - 1, y - 1, x + 1, y + 1)).tobytes()
        return tuple(sum(patch[channel::3]) / 4 for channel in range(3))

    def test_clouds_fade_out_at_the_horizon_and_stay_out_below_it(self):
        _, _, atlas = self.run_sky("fade")
        seen = {elevation: self.dome(atlas, elevation) for elevation in (20.0, 0.0, -10.0, -20.0, -40.0, -90.0)}
        self.assertGreaterEqual(seen[20.0][0], CLOUD_RED - 10, f"full vertex alpha shows the cloud layer: {seen}")
        self.assertLessEqual(seen[20.0][1], 10, seen)
        self.assertTrue(60 <= seen[0.0][0] <= 140 and 60 <= seen[0.0][1] <= 140, f"both layers show in the fade: {seen}")
        # The authored skirt has vertex alpha 0. The mirrored fill must not cover it, nor carry clouds below it.
        for elevation in (-10.0, -20.0, -40.0, -90.0):
            self.assertLessEqual(seen[elevation][0], 10, f"no clouds at {elevation} degrees: {seen}")
            self.assertGreaterEqual(seen[elevation][1], BASE_GREEN - 10, f"the base layer at {elevation} degrees: {seen}")

    def test_the_scene_dome_has_the_quarter_turn_and_the_sky_cube_has_not(self):
        from PIL import Image

        _, capture, atlas = self.run_sky("turn", one_side=True, low_alpha=1.0)
        # LWD-25: the cube holds the model as it stands, so its +X axis stays render +x.
        red = {face: self.dome(atlas, 15.0, face)[0] for face in (0, 1, 4, 5)}
        self.assertGreaterEqual(red[0], CLOUD_RED - 10, red)
        for face in (1, 4, 5):
            self.assertLessEqual(red[face], 10, red)
        # LSD-07: on the map the model's +X axis becomes +Y, north, where the overview camera looks: the top of the picture.
        image = Image.open(capture).convert("RGB")
        top = image.crop((image.width // 2 - 40, 2, image.width // 2 + 40, 12)).tobytes()
        self.assertGreaterEqual(sum(top[0::3]) / (len(top) // 3), CLOUD_RED - 40, "clouds at the top of the picture")

    def test_a_raised_dome_bone_lifts_the_fade_above_the_horizon(self):
        _, _, atlas = self.run_sky("raised", raised=500.0)
        low, high = self.dome(atlas, 15.0), self.dome(atlas, 40.0)
        self.assertLessEqual(low[0], 10, f"no clouds at 15 degrees: {low}")
        self.assertGreaterEqual(low[1], BASE_GREEN - 10, low)
        self.assertGreaterEqual(high[0], CLOUD_RED - 10, f"clouds at 40 degrees: {high}")

    def test_a_black_vertex_colour_leaves_twice_emissive(self):
        _, _, atlas = self.run_sky("emissive", *self.LIT, emissive=0.25)
        self.assertAlmostEqual(self.dome(atlas, -10.0)[1], BASE_GREEN * 0.5, delta=6)

    def test_the_vertex_colour_takes_the_scene_light(self):
        report, _, atlas = self.run_sky("light", *self.LIT, vertex_rgb=0.3, emissive=0.1)
        green = report["lighting"]["irradiance_matrices_render_basis"][1]
        # At the two lower vertex rings the reversed normal is the view direction.
        for elevation in (-5.0, -30.0):
            facing = (math.cos(math.radians(elevation)), math.sin(math.radians(elevation)), 0.0, 1.0)
            irradiance = sum(facing[row] * green[4 * column + row] * facing[column] for row in range(4) for column in range(4))
            tint = min(1.0, max(0.0, 0.3 * irradiance + 0.1))
            self.assertAlmostEqual(self.dome(atlas, elevation)[1], min(255.0, 2.0 * BASE_GREEN * tint), delta=8,
                                   msg=f"at {elevation} degrees, irradiance {irradiance}")

    def test_the_compiled_spelling_is_the_same_effect(self):
        sky = {"vertex_rgb": 0.3, "emissive": 0.1}
        _, _, source = self.run_sky("source", *self.LIT, **sky)
        _, _, compiled = self.run_sky("compiled", *self.LIT, **sky, shader="Skydome.fxo")
        for elevation in (20.0, 0.0, -10.0, -30.0, -90.0):
            self.assertEqual(self.dome(compiled, elevation), self.dome(source, elevation), f"at {elevation} degrees")
        below = self.dome(compiled, -30.0)
        self.assertLessEqual(below[0], 10, f"no clouds below the horizon: {below}")
        # Without the light the base layer would keep its stored value.
        self.assertTrue(20 <= below[1] <= BASE_GREEN - 40, f"the base layer is lit: {below}")

    def test_the_cloud_layer_scrolls_on_the_effect_clock(self):
        from PIL import Image, ImageChops

        def red(path):
            image = Image.open(path).convert("RGB")
            return image.crop((0, 0, image.width, image.height // 8)).getchannel("R")

        def change(first, second):
            data = ImageChops.difference(red(first), red(second)).tobytes()
            return sum(data) / len(data)

        # 400 ticks are 12 s: the layer moves by a quarter of its texture, one texel of the checker.
        moving = {"low_alpha": 1.0, "broken_clouds": True, "scale": 4.0, "scroll": 0.25 / 48.0}
        report, start, _ = self.run_sky("start", "--eawr-map-particle-frames", "1", **moving)
        self.assertEqual(report["skydome"]["scrolling_surfaces"], 1)
        _, later, _ = self.run_sky("later", "--eawr-map-particle-frames", "401", **moving)
        self.assertGreater(change(start, later), 15.0, "the clouds move")
        report, still, _ = self.run_sky("still", "--eawr-map-particle-frames", "401", **{**moving, "scroll": 0.0})
        self.assertEqual(report["skydome"]["scrolling_surfaces"], 0)
        self.assertLess(change(start, still), 1.0, "a scroll rate of 0 keeps the clouds still")
