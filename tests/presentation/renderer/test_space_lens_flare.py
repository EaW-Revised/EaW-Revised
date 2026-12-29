"""The sun's lens flare on a space map (docs/behaviour/sun-lens-flare.md, legacy #13395).

The runtime case mounts a list and a texture of its own over the stock game, so every part has a known place and colour. No game file
leaves the host: the maps live in the run's folder.
"""

import json
import math
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from test_space_backdrop_depth import ROOT, RUNTIME, placed, stock_file  # noqa: E402

RIG_HAND_STARTED_VIEWERS = True
WIDTH, HEIGHT, FOV = 960, 540, 20.0
RADIUS = 0.2
PARTS = ((0.5, 0, 0, 0.0), (0, 0.5, 0, 2.0))  # red on the sun, green as far beyond the middle


def flare_list(parts) -> str:
    return "<LensFlares><LensFlare Name=\"Lensflare0\">" + "".join(
        f"<Flare><Diffuse>{r}, {g}, {b}</Diffuse><Radius>{RADIUS}</Radius><Fraction>{fraction}</Fraction>"
        "<Slot_X>0</Slot_X><Slot_Y>0</Slot_Y><Num_Slots>1</Num_Slots></Flare>" for r, g, b, fraction in parts) + "</LensFlare></LensFlares>"


class LensFlareSource(unittest.TestCase):
    def test_the_flare_lies_between_the_background_and_the_world(self):
        view = (ROOT / "apps/viewer/src/lens_flare_view.cpp").read_text(encoding="utf-8")
        bands = (ROOT / "apps/viewer/src/backdrop_depth.hpp").read_text(encoding="utf-8")
        depth = float(re.search(r"CLIP_SPACE_FAR < 0\.0 \? -0\.99999976 : ([0-9.e-]+);", view).group(1))
        background = float(re.search(r"backdrop_depth_scale = ([0-9.e-]+)F;", bands).group(1))
        self.assertGreater(depth, background, "before the nearest planet")
        # Reverse Z: a ship a unit before the far plane of the widest view (near 1, far 100000).
        self.assertLess(depth, 1.0 / (99999.0 * 99999.0), "behind the furthest ship")
        self.assertIn("lens_flare_priority = -126;", view)


@unittest.skipUnless(RUNTIME, "requires the viewer GPU lane and game data")
class LensFlare(unittest.TestCase):
    def test_parts_stand_on_the_line_from_the_sun_through_the_middle(self):
        from PIL import Image, ImageChops
        root = pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"])
        ted = stock_file(root, "data/art/maps/_mp_space_polus.ted")
        with tempfile.TemporaryDirectory(prefix="lens-flare-", ignore_cleanup_errors=True) as temporary:
            directory = pathlib.Path(temporary)

            def shot(name, places, look, parts=PARTS):
                data = directory / name / "Data"
                for folder in ("Art/Maps", "Art/Textures", "XML"):
                    (data / folder).mkdir(parents=True)
                (data / "Art/Maps/proof.ted").write_bytes(placed(ted, places))
                (data / "XML/LensFlares.xml").write_text(flare_list(parts), encoding="utf-8")
                (data / "Art/Textures/lensflare.tga").write_bytes(
                    struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, 16, 16, 32, 8) + b"\xff" * (16 * 16 * 4))
                report, capture = directory / f"{name}.json", directory / f"{name}.png"
                run = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", f"{WIDTH}x{HEIGHT}", "--path",
                    str(ROOT / "apps/viewer/project"), "--log-file", str(directory / f"{name}.log"), "--", "--eawr-map",
                    "data/art/maps/proof.ted", "--eawr-mod-root", str(directory / name), "--eawr-game-root", str(root), "--eawr-populate",
                    "--eawr-lighting", "sh", "--eawr-environment", "map", "--eawr-hud", "off", "--eawr-shader-translation=off",
                    "--eawr-space-camera", ",".join(f"{value:.3f}" for value in (0, 0, 0, *look, 0, 1, 0, FOV, 10, 60000)),
                    "--eawr-report", str(report), "--eawr-capture", str(capture)],
                    cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace", timeout=300, check=False)
                self.assertTrue(run.returncode == 0 and capture.is_file(), run.stdout[-1500:])
                space = json.loads(report.read_text(encoding="utf-8"))["space"]
                return Image.open(capture).convert("RGB").resize((WIDTH, HEIGHT)), space

            def added(one, other):
                """For red and green: the box of the points a run with the flare has more of than one without, and their number."""
                result = []
                for channel in ImageChops.subtract(one, other).split()[:2]:
                    mask = channel.point(lambda value: 255 if value > 60 else 0)
                    result.append((mask.getbbox(), mask.histogram()[255]))
                return result

            sky = shot("light", {}, (0, 0, -5000))[1]
            x, y, z = sky["environment"]["light_0"]["toward_light_source"]
            flat = math.hypot(x, y)

            def toward(length, degrees=0.0):
                """A place in the direction of the sun, turned to the right in the picture; in the map's axes."""
                ahead, aside = length * math.cos(math.radians(degrees)), length * math.sin(math.radians(degrees))
                return x * ahead + y / flat * aside, y * ahead - x / flat * aside, z * ahead

            def camera(degrees):
                right, forward, up = toward(5000, degrees)
                return right, up, -forward

            def expected(look, fraction):
                """The part's middle in points of the picture."""
                def unit(v):
                    length = math.sqrt(sum(value * value for value in v))
                    return tuple(value / length for value in v)

                def cross(a, b):
                    return a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]
                forward = unit(look)
                right = unit(cross(forward, (0, 1, 0)))
                sun, scale = (x, z, -y), HEIGHT / 2 / math.tan(math.radians(FOV / 2))
                ahead, aside, above = (sum(a * b for a, b in zip(sun, axis, strict=True)) for axis in (forward, right, cross(right, forward)))
                return (WIDTH / 2 + aside / ahead * 10 / 11 * scale * (1 - fraction),
                        HEIGHT / 2 - above / ahead * 10 / 11 * scale * (1 - fraction), RADIUS / 11 * scale)

            # The planet fills the picture and hides the sun itself; the flare lies over it.
            planet = {"Moon_Large": toward(5000)}
            aside, plain = shot("aside", planet, camera(5)), shot("aside-plain", planet, camera(5), ())
            point = [row for row in aside[1]["surfaces"] if row["route"] == "lens_flare"]
            self.assertEqual([(row["status"], row["cause"]) for row in point], [("drawn", "")])
            self.assertGreater(aside[1]["lens_flare_strength"], 0.99)
            measured = added(aside[0], plain[0])
            print("lens flare", json.dumps(measured))
            for (box, count), (*_, fraction), name in zip(measured, PARTS, ("red", "green"), strict=True):
                with self.subTest(part=name):
                    self.assertIsNotNone(box, "the part is drawn over the planet")
                    middle_x, middle_y, half = expected(camera(5), fraction)
                    for value, wanted in zip(box, (middle_x - half, middle_y - half, middle_x + half, middle_y + half), strict=True):
                        self.assertAlmostEqual(value, wanted, delta=2.0)
                    self.assertGreater(count, 0.9 * (2 * half) ** 2)

            # A rock of the world before it covers it, in the middle of the picture.
            rock = {**planet, "Asteroid Medium": toward(1500)}
            middle = (WIDTH // 2 - 4, HEIGHT // 2 - 4, WIDTH // 2 + 4, HEIGHT // 2 + 4)
            for name, places, covered in (("open", planet, False), ("rock", rock, True)):
                with self.subTest(name=name):
                    pictures = [shot(f"{name}-{len(parts)}", places, camera(0), parts)[0].crop(middle) for parts in (PARTS, ())]
                    red = ImageChops.subtract(*pictures).split()[0].getextrema()
                    print("lens flare", name, red)
                    self.assertLess(red[1], 10) if covered else self.assertGreater(red[0], 60)

            away = shot("away", {}, tuple(-value for value in camera(0)))[1]
            self.assertEqual(away["lens_flare_strength"], 0, "nothing with the sun behind the camera")


if __name__ == "__main__":
    unittest.main()
