"""#9671: a galaxy under a mod whose compiled Planet.fx is the Planet_Deathstar alias keeps running.

The galaxy draws a planet whose mounted Planet effect is the compiled Planet_Deathstar alias (scene::compiled_effect_alias:
the mod's Planet.fxo and Planet_Deathstar.fxo are the same bytes) through the legacy selector, and that material carries no
planet light uniforms. The galactic light update writes those uniforms only to surfaces that carry them. The first version of
the planet clouds wrote them to every planet-route surface: the update failed and the viewer exited with code 2 a few ticks
into the campaign. This case mounts the alias for real (a temporary mod folder), runs the real viewer past the first light
update and asserts both halves: the alias planets are drawn without the uniforms and the run ends cleanly; a mod whose
Planet.fx is not the alias keeps the effect-plan route, and its surfaces still get the uniforms.
"""
import json
import math
import os
import pathlib
import subprocess
import tempfile
import unittest

from tests.galactic.test_galactic_viewer_mode import run_viewer
from tests.presentation.renderer import test_viewer_planet_hud_runtime as support

TICKS = "30"


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticModPlanetAliasRuntime(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        from tools.inventory.corpus import Corpus

        cls.directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-galactic-planet-alias-"))
        stock = Corpus(support.GAME_ROOT).read_effective("foc", "data/art/shaders/planet.fxo")
        assert stock is not None, "the installed game has no Planet.fxo"
        cls.stock_effect = bytes(stock.data)

    def mod(self, name, deathstar):
        """A mod folder with the stock compiled Planet effect and the given compiled Planet_Deathstar effect."""
        root = self.directory / name
        shaders = root / "Data/Art/Shaders"
        shaders.mkdir(parents=True, exist_ok=True)
        (root / "Data/MegaFiles.xml").write_text("<Mega_Files><File>Missing.meg</File></Mega_Files>", encoding="utf-8")
        (shaders / "Planet.fxo").write_bytes(self.stock_effect)
        (shaders / "Planet_Deathstar.fxo").write_bytes(deathstar)
        return root

    def planet_surfaces(self, result):
        surfaces = [surface for model in result["models"] for surface in model["surfaces"]
                    if surface["route"] == "planet" and surface["status"] == "drawn"]
        self.assertTrue(surfaces, f"no planet-route surface was drawn: {result['models']}")
        return surfaces

    def run_mod(self, name, mod):
        # A failed light update ends the viewer with exit code 2 ("the galactic planet light could not be updated"):
        # run_viewer asserts exit 0 and a captured report.
        result, _ = run_viewer(self, self.directory, name, "--eawr-game-root", support.GAME_ROOT,
                               "--eawr-mod-root", str(mod), "--eawr-galactic-ticks", TICKS)
        self.assertEqual(result["snapshot"]["tick"], int(TICKS))
        self.assertFalse(result["paused"])
        self.assertFalse(result.get("failure"), result.get("failure"))
        return result

    def test_the_planet_deathstar_alias_is_drawn_without_the_planet_light_uniforms_and_does_not_exit(self):
        result = self.run_mod("alias", self.mod("alias-mod", self.stock_effect))
        surfaces = self.planet_surfaces(result)
        for surface in surfaces:
            if surface["alternate"] == 0:
                # legacy #9945: the galaxy-map surface keeps the planned galaxy material, so it carries the planet light uniforms.
                self.assertTrue(surface["effect_light"], surface)
            else:
                # The legacy selector material (the close view): no effect-plan uniforms, so the light update must skip it.
                self.assertFalse(surface["effect_light"], surface)
        self.assertTrue(any(surface["alternate"] == 0 for surface in surfaces), "no galaxy-map planet surface was drawn")
        self.assertTrue(any(surface["alternate"] != 0 for surface in surfaces), "no close-view planet surface was drawn")

    def test_another_compiled_planet_effect_keeps_the_effect_plan_route_and_its_uniforms(self):
        # One byte more than the mounted Planet.fxo: the content hashes differ, so there is no alias.
        result = self.run_mod("other-shader", self.mod("other-shader-mod", self.stock_effect + b"\0"))
        for surface in self.planet_surfaces(result):
            self.assertTrue(surface["effect_light"], surface)

    def test_stock_content_keeps_the_effect_plan_route_and_its_uniforms(self):
        result, _ = run_viewer(self, self.directory, "stock", "--eawr-game-root", support.GAME_ROOT,
                               "--eawr-galactic-ticks", TICKS)
        for surface in self.planet_surfaces(result):
            self.assertTrue(surface["effect_light"], surface)


def remake_chain():
    """The mounted Remake 4.0 chain, leaf first, ';'-separated (Web Way is its leaf), or empty when the host has none."""
    chain = os.environ.get("EAWR_REMAKE_MOD_CHAIN", "")
    return chain if chain.count(";") >= 2 else ""


def disc_luminance(rows, centre, radius=11):
    """Mean luminance of a planet disc and of its upper-left half (the half the bug lit), 0..255."""
    centre_x, centre_y = centre
    whole, upper_left = [], []
    for y in range(centre_y - radius, centre_y + radius + 1):
        for x in range(centre_x - radius, centre_x + radius + 1):
            dx, dy = x - centre_x, y - centre_y
            if dx * dx + dy * dy > radius * radius:
                continue
            red, green, blue = rows[y][x][:3]
            value = 0.2126 * red + 0.7152 * green + 0.0722 * blue
            whole.append(value)
            if (dx + dy) / (radius * 1.4142) < -0.4:
                upper_left.append(value)
    return sum(whole) / len(whole), sum(upper_left) / len(upper_left)


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT and remake_chain(), "requires GPU viewer, installed FoC and the Remake 4.0 chain")
class GalacticRemakeMapPlanetsAreDark(unittest.TestCase):
    """legacy #9945: the Remake 4.0 galaxy map draws its planets as the retail map does, as dark discs.

    Retail (debug build, Remake 4.0 chain, Imperial Web Way Standard, the camera centred on Fondor, 1280x720): the discs of
    Bestine and Thyferra measure a mean luminance of 24 and 27 (0..255), the upper-left half 10 and 7. The Deathstar adapter on
    the map surface gave 58-60 and 123-127, the planned galaxy material gives 13-14 and 6. The bound sits between them: a
    disc below 45 and an upper-left half below 60 is retail-like, the washed-out grey half is not."""

    CENTRE = "44"  # Fondor of the Web Way galaxy: the camera frame below is fixed by it
    DISCS = {"Bestine": (908, 371), "Thyferra": (776, 499)}

    def test_map_planets_are_dark_discs(self):
        from tests.galactic.test_galactic_viewer_mode import ROOT
        from tests.presentation.renderer.space_map_test_support import decode_png

        executable = os.environ.get("EAWR_GODOT_EXECUTABLE")
        self.assertTrue(executable, "EAWR_GODOT_EXECUTABLE must name the pinned Godot binary")
        with tempfile.TemporaryDirectory(prefix="eawr-galactic-remake-planets-") as temporary:
            directory = pathlib.Path(temporary)
            report, capture = directory / "remake.json", directory / "remake.png"
            completed = subprocess.run(
                [executable, "--resolution", "1280x720", "--fixed-fps", "4", "--path", str(ROOT / "apps/viewer/project"), "--",
                 "--eawr-galactic", "GC_Standard_Web_Way_Imperial", "--eawr-game-root", support.GAME_ROOT,
                 "--eawr-mod-root", remake_chain(), "--eawr-galactic-paused", "no", "--eawr-galactic-dismiss-story", "yes",
                 "--eawr-galactic-ticks", "40", "--eawr-galactic-center", self.CENTRE,
                 "--eawr-report", str(report), "--eawr-capture", str(capture)],
                cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False, timeout=900)
            self.assertTrue(report.is_file(), completed.stdout)
            result = json.loads(report.read_text(encoding="utf-8"))
            self.assertEqual(completed.returncode, 0, result.get("failure") or completed.stdout)
            width, height, rows = decode_png(capture.read_bytes())
            self.assertEqual((width, height), (1280, 720))
            # The map surfaces took the planned galaxy material: they carry the planet light uniforms.
            maps = [surface for model in result["models"] for surface in model["surfaces"]
                    if surface["route"] == "planet" and surface["status"] == "drawn" and surface["alternate"] == 0]
            self.assertTrue(maps, "no galaxy-map planet surface was drawn")
            self.assertTrue(all(surface["effect_light"] for surface in maps), maps)
            for name, centre in self.DISCS.items():
                mean, upper_left = disc_luminance(rows, centre)
                self.assertLess(mean, 45.0, (name, mean, upper_left))
                self.assertLess(upper_left, 60.0, (name, mean, upper_left))


def project_planet(camera, position):
    """Screen pixel of a world position (report camera; the same projection the drag tests use)."""
    def dot(a, b): return sum(x * y for x, y in zip(a, b))
    def cross(a, b): return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
    def unit(a): return [x / math.sqrt(dot(a, a)) for x in a]
    forward = unit([t - e for t, e in zip(camera["target"], camera["eye"])])
    right = unit(cross(forward, [0, 1, 0]))
    up = cross(right, forward)
    x, y, z = position
    offset = [p - e for p, e in zip([x, z, -y], camera["eye"])]
    scale = camera["height"] / (2 * dot(offset, forward) * math.tan(math.radians(camera["vertical_fov"] / 2)))
    return camera["width"] / 2 + dot(offset, right) * scale, camera["height"] / 2 - dot(offset, up) * scale


def luminance(pixel):
    return 0.2126 * pixel[0] + 0.7152 * pixel[1] + 0.0722 * pixel[2]


def fit_disc(rows, guess, reach=4, window=60, radii=range(8, 46)):
    """The planet disc round a projected position: the circle whose outside is brightest over its inside (the disc is darker than
    the map behind it). Returns (centre_x, centre_y, radius, contrast)."""
    best = None
    height, width = len(rows), len(rows[0])
    for cy in range(int(guess[1]) - reach, int(guess[1]) + reach + 1):
        for cx in range(int(guess[0]) - reach, int(guess[0]) + reach + 1):
            sums, counts = [0.0] * (window + 2), [0] * (window + 2)
            for y in range(max(0, cy - window), min(height, cy + window + 1)):
                for x in range(max(0, cx - window), min(width, cx + window + 1)):
                    ring = int(math.hypot(x + 0.5 - cx, y + 0.5 - cy))
                    if ring <= window:
                        sums[ring] += luminance(rows[y][x])
                        counts[ring] += 1

            def mean(low, high):
                number = sum(counts[low:high])
                return sum(sums[low:high]) / number if number else 0.0

            for radius in radii:
                if radius + 8 > window:
                    continue
                contrast = mean(radius + 3, radius + 8) - mean(radius - 8, radius - 3)
                if best is None or contrast > best[3]:
                    best = (cx + 0.5, cy + 0.5, radius + 0.5, contrast)
    return best


def sector_profile(rows, disc):
    """Per 45-degree sector round the disc: (interior mean for r < 0.65 R, rim peak: the brightest 1 px ring in R-1.5..R+0.5)."""
    cx, cy, radius, _ = disc
    interior = [[] for _ in range(8)]
    rings = [dict() for _ in range(8)]
    for y in range(int(cy - radius - 3), int(cy + radius + 4)):
        for x in range(int(cx - radius - 3), int(cx + radius + 4)):
            dx, dy = x + 0.5 - cx, y + 0.5 - cy
            distance = math.hypot(dx, dy)
            sector = int(((math.atan2(dy, dx) + math.pi) / (2 * math.pi)) * 8) % 8
            value = luminance(rows[y][x])
            if distance < 0.65 * radius:
                interior[sector].append(value)
            elif radius - 1.5 <= distance <= radius + 0.5:
                rings[sector].setdefault(int(distance), []).append(value)
    result = []
    for sector in range(8):
        if not interior[sector] or not rings[sector]:
            return None
        peak = max(sum(ring) / len(ring) for ring in rings[sector].values())
        result.append((sum(interior[sector]) / len(interior[sector]), peak))
    return result


def rim_verdict(sectors):
    """(lit rim, lit interior, dark rim): the sector with the brightest rim and the sector with the darkest rim."""
    lit = max(range(8), key=lambda index: sectors[index][1])
    dark = min(range(8), key=lambda index: sectors[index][1])
    return sectors[lit][1], sectors[lit][0], sectors[dark][1]


class GalaxyRimSupport:
    """legacy #9964: the galaxy map draws a thin lit atmosphere rim round a dark planet disc (GPR-01).

    Retail (debug build, Remake 4.0 chain, Imperial Web Way Standard, the camera centred on Fondor, 1280x720) measures a lit-side rim
    of 120 and 169 (Bestine, Thyferra) against a lit-side disc interior of 12 and 61 and a far-side rim of 28 and 49, 0..255. The
    owner's reference screenshot (Remake 4.0, not stock) has a lit rim of 96-130 over a lit disc of 40-60. The planned galaxy material before the rim
    (the #9945 head) measured 55 and 42 on the lit side: the disc edge only. The bounds below sit between those and retail."""

    RESOLUTION = "1280x720"
    NEIGHBOURS = 10     # the planets nearest the screen centre that are tried
    MIN_DISCS = 2       # discs that must show the rim (the rest may be covered by labels, rings, route lines, or have no atmosphere)
    FOUND_CONTRAST = 25.0
    LIT_RIM_MINIMUM = 65.0      # 0..255: retail 96-169, the planned material without the rim 42-55
    LIT_RIM_OVER_INTERIOR = 1.5
    LIT_RIM_OVER_FAR_SIDE = 1.5

    def capture_galaxy(self, directory, name, *arguments):
        from tests.galactic.test_galactic_viewer_mode import ROOT
        from tests.presentation.renderer.space_map_test_support import decode_png

        executable = os.environ.get("EAWR_GODOT_EXECUTABLE")
        self.assertTrue(executable, "EAWR_GODOT_EXECUTABLE must name the pinned Godot binary")
        report, capture = directory / f"{name}.json", directory / f"{name}.png"
        completed = subprocess.run(
            [executable, "--resolution", self.RESOLUTION, "--fixed-fps", "4", "--path", str(ROOT / "apps/viewer/project"), "--",
             *arguments, "--eawr-galactic-paused", "no", "--eawr-galactic-dismiss-story", "yes", "--eawr-galactic-ticks", "40",
             "--eawr-report", str(report), "--eawr-capture", str(capture)],
            cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False, timeout=900)
        self.assertTrue(report.is_file(), completed.stdout)
        result = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(completed.returncode, 0, result.get("failure") or completed.stdout)
        width, height, rows = decode_png(capture.read_bytes())
        self.assertEqual(f"{width}x{height}", self.RESOLUTION)
        return result, rows

    def verdicts(self, result, rows):
        camera = result["camera"]
        projected = []
        for planet in result["planets"]:
            x, y = project_planet(camera, planet["position"])
            if 40 <= x < camera["width"] - 40 and 40 <= y < camera["height"] - 220:
                projected.append((math.hypot(x - camera["width"] / 2, y - camera["height"] / 2), planet["name"], (x, y)))
        found = []
        for _, name, guess in sorted(projected)[: self.NEIGHBOURS]:
            disc = fit_disc(rows, guess)
            sectors = sector_profile(rows, disc) if disc and disc[3] >= self.FOUND_CONTRAST else None
            if sectors:
                found.append((name, disc, rim_verdict(sectors)))
        self.assertGreaterEqual(len(found), self.MIN_DISCS, f"planets found: {found}")
        return found

    def assert_lit_rims(self, found):
        passing = [name for name, _, (lit_rim, lit_interior, dark_rim) in found
                   if lit_rim >= self.LIT_RIM_MINIMUM and lit_rim >= self.LIT_RIM_OVER_INTERIOR * lit_interior
                   and lit_rim >= self.LIT_RIM_OVER_FAR_SIDE * dark_rim]
        self.assertGreaterEqual(len(passing), self.MIN_DISCS, f"lit rim over disc and over the far side: {found}")


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT and remake_chain(), "requires GPU viewer, installed FoC and the Remake 4.0 chain")
class GalacticRemakeMapPlanetsHaveALitRim(GalaxyRimSupport, unittest.TestCase):
    # The two clean discs of the Fondor frame (the retail numbers above were measured on them): centre x, centre y, radius.
    DISCS = {"Bestine": (908.5, 371.0, 12.5), "Thyferra": (776.5, 499.0, 12.5)}

    def test_remake_map_planets_have_a_lit_rim_on_a_dark_disc(self):
        with tempfile.TemporaryDirectory(prefix="eawr-galactic-remake-rim-") as temporary:
            _, rows = self.capture_galaxy(
                pathlib.Path(temporary), "remake", "--eawr-galactic", "GC_Standard_Web_Way_Imperial", "--eawr-game-root",
                support.GAME_ROOT, "--eawr-mod-root", remake_chain(), "--eawr-galactic-center", "44")
            found = []
            for name, (x, y, radius) in self.DISCS.items():
                sectors = sector_profile(rows, (x, y, radius, 0.0))
                self.assertIsNotNone(sectors, name)
                found.append((name, (x, y, radius), rim_verdict(sectors)))
            self.MIN_DISCS = len(self.DISCS)
            self.assert_lit_rims(found)


def limb_glow(rows, first_row=300, last_row=420, column=450, reach=45, offsets=(0, 4, 8, 14)):
    """Mean luminance past the lit limb of a planet seen in the planet view, per pixel offset, 0..255.

    The limb of each row is the steepest drop of the 3-pixel smoothed luminance inside `reach` pixels of `column`; the rows must
    show the limb alone (no panel). Offsets count outward from the limb pixel (the sky side)."""
    sums = [0.0] * len(offsets)
    count = 0
    for y in range(first_row, last_row):
        values = [luminance(rows[y][x]) for x in range(column - reach, column + reach)]
        smooth = [sum(values[max(0, i - 1):i + 2]) / len(values[max(0, i - 1):i + 2]) for i in range(len(values))]
        drops = [(smooth[i + 1] - smooth[i], i) for i in range(3, len(values) - 4)]
        limb = column - reach + min(drops)[1]
        for slot, offset in enumerate(offsets):
            sums[slot] += luminance(rows[y][limb + offset])
        count += 1
    return [total / count for total in sums]


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT and remake_chain(), "requires GPU viewer, installed FoC and the Remake 4.0 chain")
class GalacticPlanetViewHasASunlitGlow(GalaxyRimSupport, unittest.TestCase):
    """legacy #10032: a planet's second additive mesh (a mod's atmosphere ring, a stock Glow quad) hangs on a mode-6 bone and is
    shifted toward light 0 (docs/behaviour/meshadditive-mode6-glow.md). The galaxy gave those bones no light, so the white band of
    the ring stayed behind the disc. Retail (debug build, Remake 4.0, Imperial Web Way Standard, Thyferra's planet view, 1280x720)
    measures a luminance of 169, 143 and 120 at 4, 8 and 14 pixels past the lit limb; the planet view before the light measured
    73, 61 and 43 (the faint unshifted ring). The bounds sit between the two, nearer retail."""

    GLOW_AT_FOUR = 120.0   # retail 169, without the light 73
    GLOW_AT_EIGHT = 95.0   # retail 143, without the light 61
    GLOW_AT_FOURTEEN = 60.0  # retail 120, without the light 43

    def test_the_planet_view_has_a_white_glow_past_the_lit_limb(self):
        with tempfile.TemporaryDirectory(prefix="eawr-galactic-glow-") as temporary:
            _, rows = self.capture_galaxy(
                pathlib.Path(temporary), "remake", "--eawr-galactic", "GC_Standard_Web_Way_Imperial", "--eawr-game-root",
                support.GAME_ROOT, "--eawr-mod-root", remake_chain(), "--eawr-galactic-focus", "109",
                "--eawr-galactic-flight-ms", "750")
            at_limb, at_four, at_eight, at_fourteen = limb_glow(rows)
            self.assertGreaterEqual(at_four, self.GLOW_AT_FOUR, (at_limb, at_four, at_eight, at_fourteen))
            self.assertGreaterEqual(at_eight, self.GLOW_AT_EIGHT, (at_limb, at_four, at_eight, at_fourteen))
            self.assertGreaterEqual(at_fourteen, self.GLOW_AT_FOURTEEN, (at_limb, at_four, at_eight, at_fourteen))


def lit_ring(rows, centre, rings=(14, 15), towards=45.0, spread=45.0):
    """Mean luminance of each 1 px ring round a disc centre, over the sector facing the light (lower right on this frame:
    45 degrees clockwise from screen right), 0..255."""
    cx, cy = centre
    values = {ring: [] for ring in rings}
    reach = max(rings) + 2
    for y in range(int(cy) - reach, int(cy) + reach + 1):
        for x in range(int(cx) - reach, int(cx) + reach + 1):
            dx, dy = x + 0.5 - cx, y + 0.5 - cy
            ring = int(math.hypot(dx, dy))
            angle = math.degrees(math.atan2(dy, dx))
            if ring in values and abs((angle - towards + 180.0) % 360.0 - 180.0) <= spread:
                values[ring].append(luminance(rows[y][x]))
    return [sum(values[ring]) / len(values[ring]) for ring in rings]


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT and remake_chain(), "requires GPU viewer, installed FoC and the Remake 4.0 chain")
class GalacticRemakeMapPlanetsHaveARing(GalaxyRimSupport, unittest.TestCase):
    """legacy #10103: the Remake 4.0 atmosphere ring is also drawn on the map, where it is about 1.5 px wide and is read from the
    smallest mip levels of its texture (docs/behaviour/texture-mip-upload.md, MT-06). Retail (debug build, Remake 4.0, Imperial Web
    Way Standard, the camera centred on Fondor, 1280x720) measures, 14 and 15 px from the disc centre toward the light (the disc
    ends near 13.4 px), 112 and 87 round Bestine and 149 and 122 round Thyferra; with black small levels we measured 43 and 45,
    and 84 and 42. The mod's additive effect samples anisotropically (MT-07), so the case runs the player's profile, which has
    anisotropy on (the retail capture profile turns it off). Measured with both rules: 87 and 52, and 126 and 83, still below
    retail; Thyferra's 14 px value is 100 without the anisotropy."""

    DISCS = {"Bestine": (908.5, 371.0), "Thyferra": (776.5, 499.0)}
    MINIMUM = {"Bestine": 58.0, "Thyferra": 85.0}  # means: ours 69 and 105, retail 100 and 136, without the ring 44 and 63
    SHARP = 112.0  # Thyferra at 14 px: ours 126 anisotropic, 100 not

    def test_remake_map_planets_have_an_atmosphere_ring_toward_the_light(self):
        with tempfile.TemporaryDirectory(prefix="eawr-galactic-remake-ring-") as temporary:
            _, rows = self.capture_galaxy(
                pathlib.Path(temporary), "remake", "--eawr-galactic", "GC_Standard_Web_Way_Imperial", "--eawr-game-root",
                support.GAME_ROOT, "--eawr-mod-root", remake_chain(), "--eawr-galactic-center", "44",
                "--eawr-render-profile", "enhanced")
            measured = {name: lit_ring(rows, centre) for name, centre in self.DISCS.items()}
            for name, rings in measured.items():
                self.assertGreaterEqual(sum(rings) / len(rings), self.MINIMUM[name], measured)
            self.assertGreaterEqual(measured["Thyferra"][0], self.SHARP, measured)


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticStockMapPlanetsHaveALitRim(GalaxyRimSupport, unittest.TestCase):
    STOCK_CAMPAIGN = "Sandbox_Equal_Footing_Empire"
    STOCK_CENTRE = "25"

    def test_stock_map_planets_have_a_lit_rim_on_a_dark_disc(self):
        with tempfile.TemporaryDirectory(prefix="eawr-galactic-stock-rim-") as temporary:
            result, rows = self.capture_galaxy(
                pathlib.Path(temporary), "stock", "--eawr-galactic", self.STOCK_CAMPAIGN, "--eawr-game-root", support.GAME_ROOT,
                "--eawr-galactic-center", self.STOCK_CENTRE)
            self.assert_lit_rims(self.verdicts(result, rows))


if __name__ == "__main__":
    unittest.main(verbosity=2)
