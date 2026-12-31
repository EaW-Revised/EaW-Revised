"""What stands inside or behind a backdrop planet of a space map (BP-75, legacy #12613).

The original draws its background first and then empties the depth, so the whole world shows over a planet wherever it stands. Ours
gives the planet a depth behind the world. The runtime case puts one glowing sign or one rock of the stock game before, inside and
behind a stock planet. No game file leaves the host: the maps live in the run's folder.
"""

import collections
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
import xml.etree.ElementTree as ET
import zlib

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tests/presentation/renderer"))
from effect_mode_fixtures import _chunk, _emitter, _group, _mini, _text, build_glow  # noqa: E402
RIG_HAND_STARTED_VIEWERS = True
RUNTIME = bool(sys.platform == "win32" and os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST")
               and os.environ.get("EAWR_GODOT_EXECUTABLE") and os.environ.get("EAWR_EAW_GAME_ROOT"))
MESH, METADATA, SUBMESH, SHADER, PLACED_OBJECT = 0x400, 0x402, 0x10100, 0x10101, 1200
CONNECTIONS, COUNTS, CONNECTED_MESH, EFFECT_POINT = 0x600, 0x601, 0x602, 0x603
SKELETON, BONE_COUNT, BONE, BONE_NAME, GEOMETRY, GEOMETRY_SIZE = 0x200, 0x201, 0x202, 0x203, 0x10000, 0x10001
HIDDEN_WORD = 32  # in the mesh metadata: count, bounds, one reserved word, then this


def chunks(blob: bytes):
    """(kind, is a group, body, offset) of each chunk."""
    offset = 0
    while offset + 8 <= len(blob):
        kind, size = struct.unpack_from("<II", blob, offset)
        length = size & 0x7fffffff
        yield kind, bool(size & 0x80000000), blob[offset + 8:offset + 8 + length], offset
        offset += 8 + length


def only_effect(model: bytes, effect: bytes) -> bytes:
    """The model with every mesh hidden that has another effect."""
    result = bytearray(model)
    for kind, _, body, start in chunks(model):
        if kind != MESH:
            continue
        names = {data.split(b"\0")[0].lower() for part, _, surface, _ in chunks(body) if part == SUBMESH
                 for field, _, data, _ in chunks(surface) if field == SHADER}
        if names != {effect}:
            at = next(offset for part, _, _, offset in chunks(body) if part == METADATA)
            struct.pack_into("<I", result, start + 8 + at + 8 + HIDDEN_WORD, 1)
    return bytes(result)


def meshes_with_bones(model: bytes) -> list:
    """(vertices, bone) of each mesh of a model."""
    sizes = [sum(struct.unpack_from("<I", size)[0] for part, _, surface, _ in chunks(body) if part == GEOMETRY
                 for field, _, size, _ in chunks(surface) if field == GEOMETRY_SIZE)
             for kind, _, body, _ in chunks(model) if kind == MESH]
    links = [struct.unpack("<2xI2xI", data) for kind, _, body, _ in chunks(model) if kind == CONNECTIONS
             for part, _, data, _ in chunks(body) if part == CONNECTED_MESH]
    return [(sizes[mesh], bone) for mesh, bone in links if mesh < len(sizes)]


def with_child_bone(model: bytes, name: str, parent: int) -> tuple:
    """The model with one more bone, at the place of its parent, and the number of that bone."""
    result, number = b"", None
    for kind, group, body, _ in chunks(model):
        if kind == SKELETON:
            parts = [(part, inner, data) for part, inner, data, _ in chunks(body)]
            assert parts[0][0] == BONE_COUNT and all(part == BONE for part, _, _ in parts[1:]), [part for part, _, _ in parts]
            number = struct.unpack_from("<I", parts[0][2])[0]
            assert number == len(parts) - 1
            parts[0] = BONE_COUNT, parts[0][1], struct.pack("<I", number + 1) + parts[0][2][4:]
            fields = [(part, data) for part, _, data, _ in chunks(parts[1][2])]  # the root: visible, at the origin, not turned
            bone = b"".join(_chunk(part, _text(name) if part == BONE_NAME else struct.pack("<I", parent) + data[4:]) for part, data in fields)
            parts.append((BONE, True, bone))
            body = b"".join(_chunk(part, data, inner) for part, inner, data in parts)
        result += _chunk(kind, body, group)
    return result, number


def without_rings(model: bytes) -> bytes:
    """The model of a planet with nothing but its body, the mesh with the most vertices. Rings and shells are see-through."""
    result, sizes = bytearray(model), [size for size, _ in meshes_with_bones(model)]
    for index, (body, start) in enumerate((body, start) for kind, _, body, start in chunks(model) if kind == MESH):
        if index != sizes.index(max(sizes)):
            at = next(offset for part, _, _, offset in chunks(body) if part == METADATA)
            struct.pack_into("<I", result, start + 8 + at + 8 + HIDDEN_WORD, 1)
    return bytes(result)


def exchanged(ted: bytes, old: str, new: str) -> bytes:
    """The map with another type of object where this one stands."""
    names = [struct.pack("<BBI", 1, 4, zlib.crc32(name.upper().encode())) for name in (old, new)]
    assert ted.count(names[0]) == 1, (old, ted.count(names[0]))
    return ted.replace(*names)


def with_effect(model: bytes, effect: str, *bones: int) -> bytes:
    """A model without effect points that gets one of this name at each of these bones, or at its middle."""
    bones = bones or (0,)
    result = b""
    for kind, group, body, _ in chunks(model):
        if kind == CONNECTIONS:
            links = [(part, data) for part, _, data, _ in chunks(body)]
            assert links[0][0] == COUNTS and links[0][1][6:] == _mini(4, struct.pack("<I", 0)), links[0]
            links[0] = COUNTS, links[0][1][:6] + _mini(4, struct.pack("<I", len(bones)))
            links += [(EFFECT_POINT, _mini(5, _text(effect)) + _mini(6, struct.pack("<I", bone)) + _mini(7, struct.pack("<I", 0))) for bone in bones]
            body = b"".join(_chunk(part, data) for part, data in links)
        result += _chunk(kind, body, group)
    return result


def haze(name: str, width: float, colour, every_vertex: bool = False) -> bytes:
    """An effect of our own: a glow of this width and colour that stays where it is. A black one cannot be seen, because it is added.
    On `every_vertex` of the mesh it hangs on there is one, for a long time."""
    how = {"rate": 1, "lifetime": 1000.0, "burst_interval": 1000.0, "mesh_mode": 3} if every_vertex else {"rate": 4, "lifetime": 4.0}
    emitter = _emitter(name, blend=1, texture="p_synthetic_glow.tga", position=_group(0), velocity=_group(0), rgb=colour,
                       size=(width, width), **how)
    return _chunk(0x900, _chunk(0, _text(name)) + _chunk(1, struct.pack("<I", 1)) + _chunk(0x800, emitter, True) + _chunk(2, b"\x01"), True)


def placed(ted: bytes, places: dict, elsewhere=(0.0, -60000.0, 0.0)) -> bytes:
    """The map with one object of each named type at its place and everything else out of sight. Without an `elsewhere` the rest stays."""
    result, waiting = bytearray(ted), {zlib.crc32(name.upper().encode()): at for name, at in places.items()}

    def walk(start, body):
        for kind, group, payload, offset in chunks(body):
            at = start + offset + 8
            if group:
                walk(at, payload)
            elif kind == PLACED_OBJECT:
                fields, position = {}, 0
                while position + 2 <= len(payload):
                    fields[payload[position]] = position + 2
                    position += 2 + payload[position + 1]
                name = struct.unpack_from("<I", payload, fields[1])[0]
                to = waiting.pop(name, elsewhere)
                if to:
                    struct.pack_into("<3f", result, at + fields[4], *to)
    walk(0, ted)
    assert not waiting, waiting
    return bytes(result)


def stock_file(root: pathlib.Path, name: str) -> bytes:
    """One file as the installed game resolves it: later archives over earlier ones, the expansion over the base game."""
    from tools.megx import read_index
    found = None
    for layer in ("GameData", "corruption"):
        for node in ET.parse(root / layer / "Data/MegaFiles.xml").iter():
            archive = root / layer / (node.text or "").strip().replace("\\", "/")
            if node.tag.lower() == "file" and archive.is_file():
                for entry in read_index(archive):
                    if entry.name.replace("\\", "/").lower() == name:
                        found = archive, entry.offset, entry.size
        if (root / layer / name).is_file():
            found = root / layer / name, 0, (root / layer / name).stat().st_size
    assert found, name
    with found[0].open("rb") as stream:
        stream.seek(found[1])
        return stream.read(found[2])


def one_colour(picture, mask) -> float:
    """How much of the masked part of a picture has one and the same colour: nearly all of an empty disc, little of a real surface."""
    counted = collections.Counter(colour for colour, inside in zip(picture.getdata(), mask.getdata(), strict=True) if inside)
    return max(counted.values(), default=0) / max(sum(counted.values()), 1)


class BackdropDepthSource(unittest.TestCase):
    def test_background_objects_lie_behind_the_world_and_before_the_sky(self):
        bands, surfaces, view = ((ROOT / f"apps/viewer/src/{name}").read_text(encoding="utf-8")
                                 for name in ("backdrop_depth.hpp", "space_environment_surfaces.cpp", "space_environment_view.cpp"))
        factors = {name: float(value) for name, value in re.findall(r"(backdrop|sky)_depth_scale = ([0-9.e-]+)F;", bands)}
        self.assertLess(0, factors["sky"])

        def depth(distance, near=10.0, far=100000.0):
            return near * (far - distance) / (distance * (far - near))
        near, last = depth(10.0), depth(99999.0)
        self.assertLess(near * factors["backdrop"], last, "a planet at the camera lies behind a ship at the end of the view")
        self.assertLess(near * factors["sky"], last * factors["backdrop"], "a sky at the camera lies behind the furthest planet")
        self.assertGreater(last * factors["sky"], 1.2e-38, "and is still a normal 32-bit number")
        self.assertIn(" background = tags.background;", view)
        self.assertIn("placed.backdrop = background;", view)
        self.assertIn("!sky && item.backdrop ? backdrop_depth_scale : 1.0F);", surfaces)  # a translated surface
        self.assertEqual(surfaces.count("material.depth_scale = backdrop_depth_scale;"), 1)
        # The sun is part of the sky's model, but stands among the planets.
        sun = surfaces[surfaces.index('item.role = "sun";'):]
        self.assertIn("item.backdrop = true;", sun[:sun.index("sun_billboard(")])

    def test_an_effect_has_the_depth_of_its_planet(self):
        """legacy #13376: the haze round a planet. Which objects lie in the band is decided in one place for both."""
        bands, plan, effects, adapter = ((ROOT / name).read_text(encoding="utf-8") for name in (
            "apps/viewer/src/backdrop_depth.hpp", "apps/viewer/src/map_mode_assets.cpp", "apps/viewer/src/map_mode_particles.cpp",
            "src/presentation/godot/particle_adapter.cpp"))
        self.assertIn("tags.background && !tags.marker && space::environment_family(model) != space::EnvironmentFamily::none", bands)
        self.assertIn("candidate.backdrop = in_backdrop_band(tags, *model) && (!hardpoints || hardpoints->environment_draws(placement.record_ordinal));", plan)
        self.assertIn("if (effect.backdrop) system.value().depth_scale = backdrop_depth_scale;", effects)
        # legacy #13548: a battle plans the effects of the background once, and leaves those of the units to UnitEmitters.
        population = (ROOT / "apps/viewer/src/map_mode_ready_population.cpp").read_text(encoding="utf-8")
        self.assertIn("if (!land && live_session && !(hardpoints && hardpoints->environment_draws(placement.record_ordinal))) continue;", plan)
        self.assertIn("if (live && std::exchange(planned, true)) return true;", population)
        self.assertIn("state.particles->stop_attached(state.debris_props->hidden_environment_records());", population)
        # An object that turns in its idle clip takes its effects along: the clip, its playback, its start and its clock are the view's.
        view = (ROOT / "apps/viewer/src/space_environment_effects.cpp").read_text(encoding="utf-8")
        self.assertIn("placement_start_frame(placement, idle.player->playable_frames())", view)
        self.assertIn("placement_start_frame(placement, ride.player->playable_frames())", plan)
        for source in (view, plan):
            self.assertEqual(source.count("assets::MapKind::space)).playback;"), 1)
        self.assertIn(".clock_offset = state.idle_offset.value_or(0U),", population)
        self.assertIn("particles->ride(std::move(attached_rides), idle_offset.value_or(0U));", effects)
        advance = effects[effects.index("bool MapParticleProvider::advance(const float delta"):]
        self.assertLess(advance.index("follow_rides(sample);"), advance.index("registry_->advance_all("))
        # A card whose depth buffer cannot hold the bands gives the planet its real depth, and then its effect as well.
        start = adapter[adapter.index("GodotParticleBackend::material_for("):]
        self.assertLess(start.index("holds_floating_depth(*rendering)"), start.index("particle_program_source("))


@unittest.skipUnless(RUNTIME, "requires the viewer GPU lane and game data")
class BackdropDepth(unittest.TestCase):
    def test_the_world_shows_over_a_planet_wherever_it_stands(self):
        from PIL import Image, ImageChops
        root = pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"])
        # Radius 1470, centre 5000 from the camera. All other places are on lines of sight that meet the planet.
        planet, sign, rock = {"Moon_Large": (0, 5000, 0)}, "Asteroid Small", "Asteroid Medium"
        scenes = {"empty": {}, "plain": {}, "sign-before": {sign: (0, 3300, 100)}, "sign-inside": {sign: (250, 4300, 100)},
                  "sign-behind": {sign: (465, 8000, 186)}, "rock-before": {rock: (150, 3300, -200)}, "rock-inside": {rock: (195, 4300, -260)}, "rock-behind": {rock: (364, 8000, -485)}}
        ted = stock_file(root, "data/art/maps/_mp_space_polus.ted")
        glowing = only_effect(stock_file(root, "data/art/models/w_pedistal_faction_10.alo"), b"meshadditive.fx")
        with tempfile.TemporaryDirectory(prefix="backdrop-depth-", ignore_cleanup_errors=True) as temporary:
            directory, pictures = pathlib.Path(temporary), {}
            for name, places in scenes.items():
                data = directory / name / "Data"
                (data / "Art/Maps").mkdir(parents=True)
                (data / "Art/Models").mkdir(parents=True)
                (data / "Art/Models/w_asteroid02.alo").write_bytes(glowing)
                (data / "Art/Maps/proof.ted").write_bytes(placed(ted, places if name == "empty" else {**planet, **places}))
                report, capture = directory / f"{name}.json", directory / f"{name}.png"
                run = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "960x540", "--path", str(ROOT / "apps/viewer/project"),
                    "--log-file", str(directory / f"{name}.log"), "--", "--eawr-map", "data/art/maps/proof.ted", "--eawr-mod-root", str(directory / name),
                    "--eawr-game-root", str(root), "--eawr-populate", "--eawr-lighting", "sh", "--eawr-environment", "map", "--eawr-hud", "off",
                    "--eawr-shader-translation=off",  # test_translated_picture_proof does the same with a translated planet
                    "--eawr-space-camera", "0,0,0,0,0,-5000,0,1,0,20,10,60000", "--eawr-report", str(report), "--eawr-capture", str(capture)],
                    cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace", timeout=300, check=False)
                self.assertTrue(run.returncode == 0 and capture.is_file(), run.stdout[-1500:])
                pictures[name] = Image.open(capture).convert("RGB")

            def differs(one, other, limit):
                """A mask of the points in which two pictures differ by more than the limit."""
                red, green, blue = ImageChops.difference(pictures[one], pictures[other]).split()
                return ImageChops.lighter(ImageChops.lighter(red, green), blue).point(lambda value: 255 if value > limit else 0)
            planet_seen, changed = differs("empty", "plain", 2), {}
            # An empty disc in place of the planet also hides the stars, and every probe stands out against it.
            self.assertLess(one_colour(pictures["plain"], planet_seen), 0.2, "the planet itself is drawn")
            for name in list(scenes)[2:]:
                probe = differs("plain", name, 8)
                # A probe beside the planet, or a planet that is not there, would prove nothing.
                changed[name] = (probe.histogram()[255], ImageChops.multiply(probe, planet_seen).histogram()[255])
            print("backdrop depth", json.dumps({"planet": planet_seen.histogram()[255], **changed}))
            for name, (count, over_planet) in changed.items():
                with self.subTest(name=name):
                    self.assertGreater(count, 30, "the probe is seen")
                    self.assertGreater(over_planet, 30, "and where it is seen there is a planet without it")

    def test_the_haze_round_a_planet_stays_round_it(self):
        """legacy #13376: a glow in the middle of a planet is wider than the planet. It shows round the planet, and not over it; and a
        rock of the world covers it, also one that stands farther away."""
        from PIL import Image, ImageChops, ImageDraw, ImageFilter
        root = pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"])
        ted = stock_file(root, "data/art/maps/_mp_space_polus.ted")
        moon = "data/art/models/w_planet_moon_high.alo"
        planet, rock = {"Moon_Large": (0, 5000, 0)}, {"Asteroid Medium": (2060, 5100, 0)}  # the rock: 22 degrees aside, just behind the glow
        # The planet of every picture has the effect: one without is drawn as one fixed mesh and has another glow (BML-01).
        black, red = (0.0, 0.0, 0.0), (0.4, 0.08, 0.04)
        scenes = {"empty": ({}, black), "planet": (planet, black), "haze": (planet, red),
                  "rock": ({**planet, **rock}, black), "rock-haze": ({**planet, **rock}, red)}
        with tempfile.TemporaryDirectory(prefix="backdrop-haze-", ignore_cleanup_errors=True) as temporary:
            directory, pictures = pathlib.Path(temporary), {}
            for name, (places, colour) in scenes.items():
                art = directory / name / "Data/Art"
                for folder in ("Maps", "Models", "Textures"):
                    (art / folder).mkdir(parents=True)
                (art / "Maps/proof.ted").write_bytes(placed(ted, places))
                (art / "Models" / pathlib.Path(moon).name).write_bytes(with_effect(stock_file(root, moon), "p_eawr_haze"))
                (art / "Models/p_eawr_haze.alo").write_bytes(haze("p_eawr_haze", 7000.0, colour))
                (art / "Textures/p_synthetic_glow.tga").write_bytes(build_glow())
                report, capture = directory / f"{name}.json", directory / f"{name}.png"
                run = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1920x1080", "--path", str(ROOT / "apps/viewer/project"),
                    "--log-file", str(directory / f"{name}.log"), "--", "--eawr-map", "data/art/maps/proof.ted", "--eawr-mod-root", str(directory / name),
                    "--eawr-game-root", str(root), "--eawr-populate", "--eawr-lighting", "sh", "--eawr-environment", "map", "--eawr-hud", "off",
                    "--eawr-shader-translation=off", "--eawr-bloom", "off", "--eawr-map-idle-offset", "0", "--eawr-map-timed-frames", "60",
                    "--eawr-map-particle-frames", "60", "--eawr-space-camera", "0,0,0,0,0,-5000,0,1,0,36,10,60000",
                    "--eawr-report", str(report), "--eawr-capture", str(capture)],
                    cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace", timeout=300, check=False)
                self.assertTrue(run.returncode == 0 and capture.is_file(), run.stdout[-1500:])
                pictures[name] = Image.open(capture).convert("RGB")
                drawn = [row for row in json.loads(report.read_text(encoding="utf-8"))["map_particles"].get("placements", [])
                         if row["effect"].endswith("p_eawr_haze.alo") and row["particles"]]
                self.assertEqual(len(drawn), 1, name)  # without a place it stands out of sight

            def differs(one, other):
                """A mask of the points in which two pictures differ."""
                red, green, blue = ImageChops.difference(pictures[one], pictures[other]).split()
                return ImageChops.lighter(ImageChops.lighter(red, green), blue).point(lambda value: 255 if value > 8 else 0)

            def share(changed, area):
                return ImageChops.multiply(changed, area).histogram()[255] / max(area.histogram()[255], 1)
            # The planet's radius is 1470: nine tenths of its disc, and a ring just beyond its edge.
            size = pictures["planet"].size  # not every host gives the size that was asked for
            across, down = size[0] / 2, size[1] / 2
            edge = down / math.tan(math.radians(18)) * math.tan(math.asin(1470 / 5000))
            disc, ring = Image.new("L", size), Image.new("L", size)

            def circle(part):
                return [across - part * edge, down - part * edge, across + part * edge, down + part * edge]
            ImageDraw.Draw(disc).ellipse(circle(0.9), fill=255)
            ImageDraw.Draw(ring).ellipse(circle(1.2), fill=255)
            ImageDraw.Draw(ring).ellipse(circle(1.1), fill=0)
            # The rock without its outline, and of that only the points that have haze when the rock is not there.
            stone = ImageChops.multiply(differs("planet", "rock").filter(ImageFilter.MinFilter(3)), differs("planet", "haze"))
            found = {"planet": share(differs("empty", "planet"), disc), "over_planet": share(differs("planet", "haze"), disc),
                     "round_it": share(differs("planet", "haze"), ring), "rock_points": stone.histogram()[255],
                     "over_rock": share(differs("rock", "rock-haze"), stone), "beside_rock": share(differs("rock", "rock-haze"), ring)}
            print("backdrop haze", json.dumps({key: round(value, 4) for key, value in found.items()}))
            self.assertGreater(found["planet"], 0.5, "the planet is where the test looks")
            self.assertGreater(found["round_it"], 0.95, "the haze shows round the planet")
            self.assertLess(found["over_planet"], 0.01, "and the planet covers what lies behind its front")
            self.assertGreater(found["beside_rock"], 0.95, "the haze is there beside the rock too")
            self.assertGreater(found["rock_points"], 30, "and lies where the rock stands")
            self.assertLess(found["over_rock"], 0.01, "but the rock covers it: the background lies behind the whole world")

    def test_a_planet_before_the_sun_covers_it(self):
        """legacy #13376: the camera looks at the sun; then a planet stands on that line, then so far to the right that the sun is
        just beside its edge, and last a rock of the world stands before the sun alone."""
        from PIL import Image
        root = pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"])
        ted = stock_file(root, "data/art/maps/_mp_space_polus.ted")
        with tempfile.TemporaryDirectory(prefix="backdrop-sun-", ignore_cleanup_errors=True) as temporary:
            directory = pathlib.Path(temporary)

            def shot(name, places, look):
                """The mean and the highest brightness in the middle of the picture and 90 points to the right of it, and the report."""
                maps = directory / name / "Data/Art/Maps"
                maps.mkdir(parents=True)
                (maps / "proof.ted").write_bytes(placed(ted, places))
                # The sun's lens flare lies over the planet (test_space_lens_flare); without it the sun and its glow are left.
                (maps.parents[1] / "XML").mkdir()
                (maps.parents[1] / "XML/LensFlares.xml").write_text("<LensFlares></LensFlares>", encoding="utf-8")
                report, capture = directory / f"{name}.json", directory / f"{name}.png"
                run = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "960x540", "--path", str(ROOT / "apps/viewer/project"),
                    "--log-file", str(directory / f"{name}.log"), "--", "--eawr-map", "data/art/maps/proof.ted", "--eawr-mod-root", str(directory / name),
                    "--eawr-game-root", str(root), "--eawr-populate", "--eawr-lighting", "sh", "--eawr-environment", "map", "--eawr-hud", "off",
                    "--eawr-shader-translation=off", "--eawr-space-camera", ",".join(f"{value:.3f}" for value in (0, 0, 0, *look, 0, 1, 0, 20, 10, 60000)),
                    "--eawr-report", str(report), "--eawr-capture", str(capture)],
                    cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace", timeout=300, check=False)
                self.assertTrue(run.returncode == 0 and capture.is_file(), run.stdout[-1500:])
                # Some hosts give a larger picture than the window that was asked for; the places are the same in it.
                picture, found = Image.open(capture).convert("RGB").resize((960, 540)), []
                for across in (480, 570):
                    points = [max(point) for point in picture.crop((across - 8, 262, across + 8, 278)).getdata()]
                    found.append((round(sum(points) / len(points), 1), max(points)))
                return found, json.loads(report.read_text(encoding="utf-8"))

            told = shot("light", {}, (0, 0, -5000))[1]["space"]
            x, y, z = told["environment"]["light_0"]["toward_light_source"]
            flat = math.hypot(x, y)

            def toward(length, degrees=0.0):
                """A place in the direction of the sun, turned to the right in the picture; in the map's axes."""
                ahead, aside = length * math.cos(math.radians(degrees)), length * math.sin(math.radians(degrees))
                return x * ahead + y / flat * aside, y * ahead - x / flat * aside, z * ahead
            # The planet's radius is 1470, that is 17.1 degrees at this distance; 90 points of the picture are 3.4 degrees.
            scenes = {"sun": {}, "planet": {"Moon_Large": toward(5000)}, "edge": {"Moon_Large": toward(5000, 18.5)}, "rock": {"Asteroid Medium": toward(1500)}}
            seen = {}
            for name, places in scenes.items():
                seen[name], report = shot(name, places, (x * 5000, z * 5000, -y * 5000))
                self.assertEqual([row["status"] for row in report["space"]["surfaces"] if row["role"] == "sun"], ["drawn"], name)
            print("backdrop sun", json.dumps(seen))
            self.assertGreater(seen["sun"][0][0], 200, "the sun is in the middle of the picture")
            self.assertGreater(seen["edge"][0][0], 200, "and still seen beside the edge of the planet")
            self.assertGreater(seen["sun"][1][0], 15, "its glow reaches the second place")
            self.assertLess(seen["edge"][1][0], seen["sun"][1][0] / 2, "and does not lie over the planet")
            for name in ("planet", "rock"):
                with self.subTest(name=name):
                    self.assertLess(seen[name][0][1], 200, f"the {name} before the sun covers it")

    def geonosis(self, directory, name, tick, *more):
        """The picture of a skirmish on Geonosis at this tick, 30 of them a second."""
        from PIL import Image
        run = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--fixed-fps", "60", "--resolution", "960x540", "--path",
            str(ROOT / "apps/viewer/project"), "--log-file", str(directory / f"{name}.log"), "--",
            "--eawr-map", "data/art/maps/_mp_space_geonosis.ted", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"], "--eawr-populate",
            "--eawr-live-session", "skirmish", "--eawr-skirmish-seed", "13234", "--eawr-skirmish-slot", "1:Rebel:0:human",
            "--eawr-skirmish-slot", "2:Empire:1:human", "--eawr-live-player", "1", "--eawr-live-begin", "auto", "--eawr-live-ai", "off",
            "--eawr-live-step", "1", "--eawr-live-ticks", str(tick + 5), "--eawr-live-capture-ticks", str(tick), "--eawr-environment", "map",
            "--eawr-lighting", "sh", "--eawr-shadows", "on", "--eawr-hud", "off", "--eawr-audio", "off",
            "--eawr-report", str(directory / f"{name}.json"), "--eawr-capture", str(directory / f"{name}.png"), *more],
            cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace", timeout=300, check=False)
        picture = directory / f"{name}_t{tick:04}.png"
        self.assertTrue(run.returncode == 0 and picture.is_file(), run.stdout[-1500:])
        return Image.open(picture).convert("RGB")

    def test_a_battle_draws_the_haze_of_its_planet(self):
        """legacy #13548: the planet of a skirmish has a glow in its middle that is wider than itself. The battle draws it, round the
        planet and not over it, and draws no other effect of the map twice: the ships keep their own."""
        from PIL import ImageChops, ImageFilter
        root = pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"])
        ted = stock_file(root, "data/art/maps/_mp_space_geonosis.ted")
        planet = "data/art/models/w_planet_geonosis_high.alo"
        black, red = (0.0, 0.0, 0.0), (0.4, 0.08, 0.04)
        with tempfile.TemporaryDirectory(prefix="backdrop-battle-haze-", ignore_cleanup_errors=True) as temporary:
            directory, pictures = pathlib.Path(temporary), {}
            for name, colour in (("empty", black), ("planet", black), ("haze", red)):
                art = directory / name / "Data/Art"
                for folder in ("Maps", "Models", "Textures"):
                    (art / folder).mkdir(parents=True)
                if name == "empty":
                    (art / "Maps/_mp_space_geonosis.ted").write_bytes(placed(ted, {"Geonosis_Backdrop_Large": (0.0, -60000.0, 0.0)}, None))
                (art / "Models" / pathlib.Path(planet).name).write_bytes(with_effect(without_rings(stock_file(root, planet)), "p_eawr_haze"))
                (art / "Models/p_eawr_haze.alo").write_bytes(haze("p_eawr_haze", 19000.0, colour))
                (art / "Textures/p_synthetic_glow.tga").write_bytes(build_glow())
                pictures[name] = self.geonosis(directory, name, 60, "--eawr-mod-root", str(directory / name), "--eawr-shader-translation=off", "--eawr-bloom", "off")
                report = json.loads((directory / f"{name}.json").read_text(encoding="utf-8"))
                running = [(row["effect"].rsplit("/", 1)[-1], row["particles"] > 0) for row in report.get("map_particles", {}).get("placements", [])]
                self.assertEqual(running, [("p_eawr_haze.alo", True)], name)
                self.assertEqual((report["populate"]["attached_effects"]["composed"], report["populate"]["attached_effects"]["records"]), (True, 1), name)

            def differs(one, other):
                red_part, green, blue = ImageChops.difference(pictures[one], pictures[other]).split()
                return ImageChops.lighter(ImageChops.lighter(red_part, green), blue).point(lambda value: 255 if value > 8 else 0)
            glow, body = differs("planet", "haze"), differs("empty", "planet").filter(ImageFilter.MedianFilter(5))
            inside = body.filter(ImageFilter.MinFilter(9))  # without the outline of the planet
            found = {"planet": inside.histogram()[255], "glow": glow.histogram()[255],
                     "over_planet": ImageChops.multiply(glow, inside).histogram()[255]}
            print("backdrop battle haze", json.dumps(found))
            self.assertGreater(found["planet"], 10000, "the planet covers a good part of the view")
            self.assertGreater(found["glow"], 5000, "the haze shows in the battle")
            self.assertLess(found["over_planet"], found["planet"] * 0.02, "and the planet covers what lies behind its front")

    def test_a_haze_on_every_vertex_is_whole(self):
        """legacy #13548: the haze of a mod's red planet is a glow on each of the 732 vertices of a mesh. Ours had 256 of them."""
        root = pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"])
        planet = "data/art/models/w_planet_geonosis_high.alo"
        stock = stock_file(root, planet)
        # Two points of one name under two meshes: each has the glows of its own mesh.
        by_bone = {bone: count for count, bone in reversed(meshes_with_bones(stock))}  # a point binds the first mesh of its bone
        (vertices, parent), (fewer, other) = sorted(((count, bone) for bone, count in by_bone.items()), reverse=True)[:2]
        self.assertGreater(vertices, 256, "more than an effect gets that says nothing of its need")
        self.assertNotEqual(vertices, fewer)
        with tempfile.TemporaryDirectory(prefix="backdrop-vertex-haze-", ignore_cleanup_errors=True) as temporary:
            directory = pathlib.Path(temporary)
            art = directory / "mod/Data/Art"
            for folder in ("Models", "Textures"):
                (art / folder).mkdir(parents=True)
            model, bone = with_child_bone(stock, "p_eawr_haze", parent)
            model, second = with_child_bone(model, "p_eawr_haze", other)
            (art / "Models" / pathlib.Path(planet).name).write_bytes(with_effect(model, "p_eawr_haze", second, bone))
            (art / "Models/p_eawr_haze.alo").write_bytes(haze("p_eawr_haze", 20.0, (0.0, 0.0, 0.0), every_vertex=True))
            (art / "Textures/p_synthetic_glow.tga").write_bytes(build_glow())
            self.geonosis(directory, "vertices", 30, "--eawr-mod-root", str(directory / "mod"))
            report = json.loads((directory / "vertices.json").read_text(encoding="utf-8"))
        rows = [row for row in report["map_particles"]["placements"] if row["effect"].endswith("/p_eawr_haze.alo")]
        print("backdrop vertex haze", json.dumps({"vertices": [vertices, fewer], "rows": [(row["particles"], row["capacity"]) for row in rows]}))
        self.assertEqual({row["identity"].rsplit("#", 1)[-1]: row["particles"] for row in rows}, {"0": fewer, "1": vertices})

    def test_the_smoke_of_a_battle_goes_with_its_rock(self):
        """legacy #13548: the great pieces of Alderaan turn in their idle clips, and smoke comes out of them. Its sources turn too.
        Their own map has one player, so a piece takes the place of the planet of a skirmish map."""
        ted = stock_file(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]), "data/art/maps/_mp_space_geonosis.ted")
        with tempfile.TemporaryDirectory(prefix="backdrop-battle-smoke-", ignore_cleanup_errors=True) as temporary:
            directory, sources, moments = pathlib.Path(temporary), [], []
            maps = directory / "mod/Data/Art/Maps"
            maps.mkdir(parents=True)
            (maps / "_mp_space_geonosis.ted").write_bytes(exchanged(ted, "Geonosis_Backdrop_Large", "Destroyed_Planet_Remains_Part_1"))
            for tick in (150, 195):  # the report tells of the end of a run, and a shorter one ends at 120 all the same
                name = f"smoke-{tick}"
                self.geonosis(directory, name, tick, "--eawr-mod-root", str(directory / "mod"))
                report = json.loads((directory / f"{name}.json").read_text(encoding="utf-8"))
                moments.append(report["space"]["effect_clock"]["tick_at_capture"])
                sources.append({row["identity"]: row["origin"] for row in report["map_particles"]["placements"]
                                if row["effect"].endswith("/p_smoketrail02.alo") and row["particles"] > 0})
            early, late = sources
            self.assertGreaterEqual(moments[1] - moments[0], 30, "the two reports tell of two moments")
            self.assertEqual(sorted(early), sorted(late))
            moved = sorted(math.dist(early[identity], late[identity]) for identity in early)
            print("backdrop battle smoke", json.dumps({"sources": len(moved), "moved": [round(moved[0], 1), round(moved[-1], 1)]} if moved else {}))
            self.assertGreaterEqual(len(moved), 10, "a piece has ten of them")
            self.assertGreater(moved[0], 0.5, "each of them has moved in a second and a half")

    def test_a_battle_shows_the_planet_behind_its_map(self):
        """Geonosis of the stock game as a skirmish opens it, with the setting of a player and with our own shaders alone."""
        from PIL import ImageChops
        root = pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"])
        ted = stock_file(root, "data/art/maps/_mp_space_geonosis.ted")
        with tempfile.TemporaryDirectory(prefix="backdrop-battle-", ignore_cleanup_errors=True) as temporary:
            directory = pathlib.Path(temporary)

            data = directory / "without/Data/Art/Maps"
            data.mkdir(parents=True)
            (data / "_mp_space_geonosis.ted").write_bytes(placed(ted, {"Geonosis_Backdrop_Large": (0.0, -60000.0, 0.0)}, None))
            for name, more in {"player": (), "ours": ("--eawr-shader-translation=off",)}.items():
                with self.subTest(name=name):
                    # The same setting without the planet, so that nothing but the planet can differ.
                    empty = self.geonosis(directory, name + "-empty", 30, "--eawr-mod-root", str(directory / "without"), *more)
                    picture = self.geonosis(directory, name, 30, *more)
                    red, green, blue = ImageChops.difference(empty, picture).split()
                    seen = ImageChops.lighter(ImageChops.lighter(red, green), blue).point(lambda value: 255 if value > 2 else 0)
                    count, share = seen.histogram()[255], one_colour(picture, seen)
                    print("backdrop battle", json.dumps({"setting": name, "planet": count, "of_one_colour": round(share, 3)}))
                    self.assertGreater(count, 20000, "the planet covers a good part of the view")
                    self.assertLess(share, 0.2, "and it is no empty disc")


if __name__ == "__main__":
    unittest.main()
