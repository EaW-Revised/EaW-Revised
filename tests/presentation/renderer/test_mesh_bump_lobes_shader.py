"""The lobe hull's own shader text gives the recorded colours (CEM-32).

The full form (mesh_bump_lobes_full_form.py) gives results recorded from the mod's effect for invented inputs. The form the
game draws has its own recorded results and stays near the full form. Both texts are run in Python (shader_text_runner.py), so
a change to the arithmetic fails here without a graphics card.
"""
from pathlib import Path
import re
import sys
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from mesh_bump_lobes_full_form import FULL_FORM
from shader_text_runner import Mat4, Vec, adapter_source, load

HEADER = ROOT / "src/presentation/godot/legacy/mesh_bump_lobes_colorize.hpp"
TABLE = ROOT / "tests/presentation/renderer/legacy_registry_tests.cpp"
FULL_FUNCTIONS = ("eawr_unit", "eawr_brightness", "eawr_fifth", "eawr_all_light", "eawr_fill_light", "eawr_highlight",
                  "eawr_sheen", "eawr_stored_albedo", "fragment")
FLAT = ((0.0, 0.0, 0.0), (0.0, 0.0, 0.0))
BENT = ((0.12, 0.02, 0.05), (0.03, -0.04, -0.08))  # the normal's change per pixel, render axes
SKY = (0.3, 0.5, 0.7)
# name, base texel, normal-map texel, bend, share of the fog that is clear (None: a scene without a sky), recorded colour
PIXELS = (
    ("paint", (.6, .3, .2, .5), (.55, .46, 1., .35), FLAT, None, (0.829347, 0.479557, 0.384985)),
    ("metal", (.25, .2, .12, 0.), (.5, .5, 0., .8), FLAT, None, (0.584917, 0.483019, 0.258127)),
    ("polished mix", (.2, .4, .6, .25), (.42, .6, .4, 1.), FLAT, None, (0.27949, 0.517058, 0.716035)),
    ("bent", (.14, .12, .15, 0.), (.5, .5, .2, .6), BENT, None, (0.564401, 0.490925, 0.497272)),
    ("sky and fog", (.4, .45, .5, 0.), (.6, .5, .1, .9), FLAT, 0.7, (0.42915, 0.589595, 0.662761)),
)

FUNCTIONS = ("eawr_unit", "eawr_brightness", "eawr_fifth", "eawr_fill_even", "eawr_fill_odd", "eawr_sun_share", "eawr_opening",
             "eawr_peak", "eawr_edge", "eawr_pair", "eawr_side_pairs", "eawr_stored_albedo", "fragment")
# The same surfaces in a light state that is a fill plus one sun: the full form, the form the game draws.
DRAWN_PIXELS = (
    ("paint", (0.812334, 0.467919, 0.375212), (0.809508, 0.463076, 0.369149)),
    ("metal", (0.515464, 0.458496, 0.257028), (0.508198, 0.452460, 0.254839)),
    ("polished mix", (0.260950, 0.503883, 0.739535), (0.259885, 0.500843, 0.735608)),
    ("bent", (0.464553, 0.430642, 0.455201), (0.453503, 0.420072, 0.444652)),
    ("sky and fog", (0.439952, 0.621306, 0.701168), (0.442314, 0.620685, 0.698766)),
)
# Painted surfaces turned away from the sun, under the same light: mesh normal, direction to the eye, normal-map texel.
DARK_BASE = (.6, .3, .2, .5)
DARK_PIXELS = (
    ("just past the shadow line", (-.55, .8, -.25), (.4, .85, -.3), (.5, .5, 1., .35),
     (0.360416, 0.220959, 0.202719), (0.359564, 0.219882, 0.201502)),
    ("far behind it", (-.7, -.35, .6), (-.5, -.2, .85), (.5, .5, 1., .35),
     (0.148624, 0.091312, 0.106504), (0.147398, 0.089729, 0.104774)),
    ("seen from below", (-.25, -.95, .1), (-.35, -.9, .3), (.5, .5, .7, .45),
     (0.041509, 0.025167, 0.039322), (0.033216, 0.019173, 0.034851)),
    ("seen from -x", (-.96, .15, .2), (-.95, .25, .1), (.5, .5, 1., .35),
     (0.220844, 0.133612, 0.134731), (0.220158, 0.132585, 0.133425)),
    ("seen from +z", (-.1, .1, .98), (.1, .2, .95), (.5, .5, 1., .35),
     (0.206299, 0.132959, 0.166541), (0.205505, 0.131832, 0.165117)),
)


def unit(values):
    size = sum(v * v for v in values) ** 0.5
    return Vec(v / size for v in values)


def numbers(text):
    return [float(v) for v in re.findall(r"(-?\d+\.\d+)F", text)]


def light_table(text, name):
    found = numbers(re.search(name + r"\{\{(.*?)\}\};", text, re.S).group(1))
    matrices = []
    for x, y, z, constant, xx, yy in (found[i:i + 6] for i in range(0, 18, 6)):
        matrices.append(Mat4(((xx, 0., 0., x), (0., yy, 0., y), (0., 0., -xx - yy, z), (x, y, z, constant))))
    return matrices


def shader(full=False):
    text = TABLE.read_text(encoding="utf-8")
    rows = numbers(re.search(r"recorded_lobes\{\{(.*?)\}\};", text, re.S).group(1))
    lobes = [rows[i:i + 8] for i in range(0, len(rows), 8)]
    assert len(lobes) == 16
    values = {
        "BaseTexture": "base", "NormalTexture": "normal", "eawr_sky_cube": "sky", "UV": None,
        "eawr_sky_cube_uv": lambda direction: direction, "textureLod": lambda *_: Vec((*SKY, 1.0)),
        "CAMERA_POSITION_WORLD": Vec((3., 5., -9.)), "eawr_world_position": Vec((1., -2., 4.)),
        "eawr_world_normal": unit((.2, .9, -.38)), "eawr_world_tangent": unit((.95, -.2, .03)),
        "eawr_world_binormal": unit((.05, .35, .93)),
        "eawr_emissive": Vec((.02, .01, .03)), "eawr_diffuse": Vec((.9, 1., .8)), "eawr_specular": Vec((.5, .6, .7)),
        "eawr_colorization": Vec((.2, .5, .9)), "eawr_unit_colorization": Vec((0., 0., 0., -1.)),
        "eawr_light_scale": Vec((1., .8, .9, 1.)), "eawr_unit_light_scale": Vec((1., 1., 1.)),
        "eawr_light_direction": Vec((.8, .36, -.48)), "eawr_light_diffuse": Vec((1.2, 1.1, .9)),
        "eawr_light_specular": Vec((1., .9, .8)), "eawr_distance_fog_vals": Vec((1., 0.)),
        "eawr_lobe_direction": [Vec(row[:4]) for row in lobes], "eawr_lobe_color": [Vec(row[4:]) for row in lobes],
    }
    for prefix, name in (("eawr_sph_", "lobe_light_all"), ("eawr_sph_fill_", "lobe_light_fill")):
        for channel, matrix in zip("rgb", light_table(text, name)):
            values[prefix + channel] = matrix
    header = HEADER.read_text(encoding="utf-8")
    if full:
        return load(adapter_source(header, "shader_head", "shader_shared") + FULL_FORM, FULL_FUNCTIONS, overrides=values)
    terms = numbers(re.search(r"recorded_light_terms\{\{(.*?)\}\};", text, re.S).group(1))
    values["eawr_light_terms"] = [Vec(terms[i:i + 4]) for i in range(0, len(terms), 4)]
    assert len(values["eawr_light_terms"]) == 25
    return load(adapter_source(header, "shader_head", "shader_shared", "shader_tail"), FUNCTIONS, overrides=values)


def draw(scope, base, normal, bend, clear):
    scope["texture"] = lambda sampler, uv: Vec(base if sampler == "base" else normal)
    scope["textureSize"] = lambda sampler, level: Vec((3 if clear is None else 384, 2))
    scope["eawr_projected_position"] = Vec((clear or 0.0, 0., 0.))
    scope["dFdx"], scope["dFdy"] = (lambda v, d=d: Vec(d) for d in bend)
    return scope["fragment"]()[0].items


def draw_from(scope, normal, to_eye, texel):
    """One pixel whose normal map is flat, so the mesh normal is the surface's own."""
    scope["eawr_world_normal"], scope["eawr_world_position"] = unit(normal), Vec((0., 0., 0.))
    scope["CAMERA_POSITION_WORLD"] = 10.0 * unit(to_eye)
    return draw(scope, DARK_BASE, texel, FLAT, None)


class LobeHullShader(unittest.TestCase):
    def test_full_form_gives_the_recorded_pixels_of_the_effect(self):
        scope = shader(full=True)
        for name, base, normal, bend, clear, expected in PIXELS:
            with self.subTest(name):
                for got, want in zip(draw(scope, base, normal, bend, clear), expected):
                    self.assertAlmostEqual(got, want, delta=2e-5)

    def test_full_form_team_colour_and_unit_light_scale(self):
        scope = shader(full=True)
        _, base, normal, bend, clear, expected = PIXELS[0]
        scope["eawr_unit_colorization"], scope["eawr_colorization"] = Vec((.2, .5, .9, 1.)), Vec((1., 0., 0.))
        for got, want in zip(draw(scope, base, normal, bend, clear), expected):
            self.assertAlmostEqual(got, want, delta=2e-5)
        scope["eawr_unit_light_scale"] = Vec((.5, .5, .5))
        self.assertTrue(all(g < w for g, w in zip(draw(scope, base, normal, bend, clear), expected)))

    def test_full_form_has_no_fog_without_a_sky(self):
        scope = shader(full=True)
        _, base, normal, bend, clear, expected = PIXELS[0]
        scope["eawr_distance_fog_vals"] = Vec((0., 0.))  # everything fogged
        for got, want in zip(draw(scope, base, normal, bend, clear), expected):
            self.assertAlmostEqual(got, want, delta=2e-5)

    def test_the_drawn_form_gives_its_recorded_colours_and_stays_near_the_full_form(self):
        scope = shader()
        for (name, base, normal, bend, clear, _), (same, full, drawn) in zip(PIXELS, DRAWN_PIXELS):
            self.assertEqual(name, same)
            with self.subTest(name):
                for got, want, near in zip(draw(scope, base, normal, bend, clear), drawn, full):
                    self.assertAlmostEqual(got, want, delta=2e-5)
                    self.assertAlmostEqual(got, near, delta=0.02)

    def test_the_drawn_form_on_the_dark_side(self):
        # In turn: the sun's body light past the shadow line, the light opposite the sun, the back of the three axis pairs.
        scope = shader()
        for name, normal, to_eye, texel, full, drawn in DARK_PIXELS:
            with self.subTest(name):
                for got, want, near in zip(draw_from(scope, normal, to_eye, texel), drawn, full):
                    self.assertAlmostEqual(got, want, delta=2e-5)
                    self.assertAlmostEqual(got, near, delta=0.02)

    def test_the_drawn_form_has_no_step_at_the_shadow_line(self):
        scope, sun, level = shader(), Vec((.8, .36, -.48)), unit((.48, 0., .8))
        for to_eye in (.9 * sun + .436 * level, -.9 * sun + .436 * level):  # the sun behind the camera, and before it
            lit, dark = (draw_from(scope, (level + turn * sun).items, to_eye.items, (.5, .5, 1., .35)) for turn in (.001, -.001))
            for a, b in zip(lit, dark):
                self.assertAlmostEqual(a, b, delta=0.005)

    def test_the_drawn_form_keeps_the_team_colour_the_unit_light_scale_and_a_clear_space(self):
        scope = shader()
        _, base, normal, bend, clear, _ = PIXELS[0]
        first = draw(scope, base, normal, bend, clear)
        scope["eawr_distance_fog_vals"] = Vec((0., 0.))  # everything fogged
        self.assertEqual(draw(scope, base, normal, bend, clear), first)
        scope["eawr_unit_colorization"], scope["eawr_colorization"] = Vec((.2, .5, .9, 1.)), Vec((1., 0., 0.))
        self.assertEqual(draw(scope, base, normal, bend, clear), first)
        scope["eawr_unit_light_scale"] = Vec((.5, .5, .5))
        self.assertTrue(all(g < w for g, w in zip(draw(scope, base, normal, bend, clear), first)))


if __name__ == "__main__":
    unittest.main()
