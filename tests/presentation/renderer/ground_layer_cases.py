"""Hard-edged ground textures and ground relief of a land map (docs/behaviour/land-ground-layers.md, land-ground-relief.md):
fixture and cases.

The fixture is the star sky fixture's map (tests/assets/fixtures/star_sky_fixture.py) with a ground of three plain textures
side by side: red, green and blue, in slot order. The graphical case draws it twice, once with the green texture marked
(field 0x12), and reads the picture along a line across the seams. The relief case gives the three textures one colour and
three relief textures: leaning along U, against it, and none. The sharing case lets the three name one striped picture, each with
a size, turn and tint of its own. test_map_star_sky.py runs these cases.
"""

from __future__ import annotations

import math
import os
import pathlib
import re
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

TEXTURES = (("eawr_ground_red", (200, 0, 0, 255)), ("eawr_ground_green", (0, 200, 0, 255)),
            ("eawr_ground_blue", (0, 0, 200, 255)))
CELL = 20.0
# The first sample column of the green and of the blue texture; the cell before each holds the seam.
GREEN_FROM, BLUE_FROM = 11, 21


GREY = 50
LEAN = 0.6  # the relief's lean along U; its upward part is 0.8
RELIEFS = ("eawr_ground_lean_u", "eawr_ground_lean_back", None)
# For the cases that compare pictures to the pixel or a colour with a rule's number: a compressed colour is a step or two off.
UNPACKED = ("--eawr-ground-colours", "unpacked")


def _texel(value: float) -> int:
    return round((value + 1.0) / 2.0 * 255.0)


def ted_bytes(green_marked: bool, reliefs=(), highlight=None, names=tuple(name for name, _ in TEXTURES), mappings=()) -> bytes:
    width, height = base.TERRAIN_WIDTH, base.TERRAIN_HEIGHT
    root = base._mini(0, struct.pack("<I", 0x0201)) + base._mini(1, struct.pack("<I", 1))
    header = (base._mini(0, struct.pack("<I", width)) + base._mini(1, struct.pack("<I", height))
              + base._mini(4, struct.pack("<I", width * height)) + base._mini(5, struct.pack("<I", len(TEXTURES))))
    materials = b"".join(base._chunk(3, base._mini(0x0C, base._cstring(name + ".tga")) + (mappings[slot] if mappings else b"")
                                     + base._mini(0x12, bytes([green_marked and slot == 1]))
                                     + (base._mini(0x13, base._cstring(reliefs[slot] + ".tga"))
                                        if reliefs and reliefs[slot] else b"")
                                     + (base._mini(0x0B, struct.pack("<3f", *highlight)) if highlight else b""))
                         for slot, name in enumerate(names))
    line = b"".join(struct.pack("<hBB", 0, (column >= GREEN_FROM) + (column >= BLUE_FROM), 255) for column in range(width))
    plane = line * height
    terrain = base._chunk(0, header) + base._chunk(2, materials, True) + base._chunk(5, plane)
    environments = base._chunk(256, base._chunk(4, base._chunk(6, star.environment_minis()), True), True)
    passable = struct.pack("<hBB", 0, 0, 255) * (width * height)
    main = (environments + base._chunk(257, terrain, True) + base._chunk(266, passable)
            + base._chunk(267, b"", True) + base._chunk(258, base._chunk(1, b"", True), True))
    return struct.pack("<II", 0, len(root)) + root + base._chunk(1, main, True)


def write_fixture_root(root: pathlib.Path, green_marked: bool) -> pathlib.Path:
    star.write_fixture_root(root)
    art = root / "GameData" / "Data" / "Art"
    (art / "Maps" / "EAWR_SCENE_SYNTHETIC.TED").write_bytes(ted_bytes(green_marked))
    for name, colour in TEXTURES:
        (art / "Textures" / f"{name}.dds").write_bytes(base.dds_bytes(colour))
    return root


def _block(rgba) -> bytes:
    red, green, blue, alpha = rgba
    colour = round(red / 255 * 31) << 11 | round(green / 255 * 63) << 5 | round(blue / 255 * 31)
    return struct.pack("<BB6xHHI", alpha, alpha, colour, colour, 0)


def bc3_bytes(rgba, edge: int = 16) -> bytes:
    """One colour as a block-compressed file with all its smaller levels."""
    block = _block(rgba)
    levels = edge.bit_length()
    header = struct.pack("<4sIIIIIII", b"DDS ", 124, 0xA1007, edge, edge, edge * edge, 0, levels) + b"\0" * 44
    header += struct.pack("<II4sIIIII", 32, 4, b"DXT5", 0, 0, 0, 0, 0) + struct.pack("<IIIII", 0x401008, 0, 0, 0, 0)
    assert len(header) == 128
    return header + b"".join(block * max(1, (edge >> level) // 4) ** 2 for level in range(levels))


def write_relief_root(root: pathlib.Path, relief_bytes=base.dds_bytes, highlight=None, alpha: int = 0, reliefs=RELIEFS) -> pathlib.Path:
    """Three grey textures, told apart by their relief alone. Their alpha is the strength of the highlight. Without `reliefs` the
    map names no relief texture at all."""
    star.write_fixture_root(root)
    art = root / "GameData" / "Data" / "Art"
    (art / "Maps" / "EAWR_SCENE_SYNTHETIC.TED").write_bytes(ted_bytes(False, reliefs, highlight))
    for name, _ in TEXTURES:
        (art / "Textures" / f"{name}.dds").write_bytes(base.dds_bytes((GREY, GREY, GREY, alpha)))
    for name, lean in zip(RELIEFS, (LEAN, -LEAN)):
        (art / "Textures" / f"{name}.dds").write_bytes(relief_bytes((_texel(lean), 128, _texel(0.8), 255)))
    return root


# Units per repeat (0x07), turn (0x08) and tint (0x0a) of the three layers that show one picture. The map's middle line runs
# along the middle of a stripe of the turned one.
SHARED_MAPPINGS = tuple(base._mini(0x07, struct.pack("<f", size)) + base._mini(0x08, struct.pack("<f", turn))
                        + base._mini(0x0A, struct.pack("<3f", *tint))
                        for size, turn, tint in ((160.0, 0.0, (1.0, 1.0, 1.0)), (40.0, 0.0, (1.0, 0.5, 0.5)), (192.0, math.pi / 2, (0.5, 0.5, 1.0))))


def write_shared_root(root: pathlib.Path, shared: bool) -> pathlib.Path:
    """A striped picture under the three layers: one file that all three name, or a file for each. Those three differ in their smaller
    levels only, which the ground does not read, so they are other files with the same look."""
    star.write_fixture_root(root)
    art = root / "GameData" / "Data" / "Art"
    names = [TEXTURES[0 if shared else slot][0] for slot in range(3)]
    (art / "Maps" / "EAWR_SCENE_SYNTHETIC.TED").write_bytes(ted_bytes(False, names=names, mappings=SHARED_MAPPINGS))
    stripes = (_block((240, 240, 240, 0)) * 2 + _block((60, 60, 60, 0)) * 2) * 4
    for slot, (name, _) in enumerate(TEXTURES):
        file = bc3_bytes((10 + slot * 80, 0, 0, 0))
        (art / "Textures" / f"{name}.dds").write_bytes(file[:128] + stripes + file[128 + len(stripes):])
    return root


def pixel_of(camera: dict, size, x: float, y: float):
    """The pixel that shows the ground point (x, y) of the map; render space is (x, 0, -y)."""
    assert camera["projection"] == "perspective", camera
    subtract = lambda a, b: [p - q for p, q in zip(a, b)]  # noqa: E731
    dot = lambda a, b: sum(p * q for p, q in zip(a, b))  # noqa: E731
    cross = lambda a, b: [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]  # noqa: E731
    unit = lambda a: [p / math.sqrt(dot(a, a)) for p in a]  # noqa: E731
    forward = unit(subtract(camera["target"], camera["position"]))
    right = unit(cross(forward, camera["up"]))
    up = cross(right, forward)
    offset = subtract([x, 0.0, -y], camera["position"])
    half = math.tan(math.radians(camera["fov_degrees"]) / 2.0) * dot(offset, forward)
    width, height = size
    return (round(width / 2 + dot(offset, right) / half * height / 2 - 0.5),
            round(height / 2 - dot(offset, up) / half * height / 2 - 0.5))


class GroundLayerStructure(unittest.TestCase):
    def test_the_ground_program_reads_the_cell_table_in_layer_order(self):
        shaders = (ROOT / "apps/viewer/src/land_look_shaders.hpp").read_text(encoding="utf-8")
        ground = shaders[shaders.index("vec4 eawr_layer_weights("):shaders.index("vec3 eawr_terrain_albedo()")]
        self.assertEqual(ground.count("texelFetch(eawr_cell_layers"), 2)
        self.assertEqual(shaders.count("texelFetch(eawr_cell_layers"), 2, "one reader for the plain and the relief ground")
        self.assertEqual(shaders.count("vec4 weights = eawr_layer_weights(layers);"), 2)
        self.assertLess(ground.index("bits.y >> 4"), ground.index("bits.x >> 4"), "from the top layer down")
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        self.assertIn("terrain::table_layers(blend, column, row)", look)

    def test_the_fixture_marks_only_the_green_texture(self):
        plain, marked = ted_bytes(False), ted_bytes(True)
        self.assertEqual(len(plain), len(marked))
        self.assertEqual(sum(a != b for a, b in zip(plain, marked)), 1)

    def test_every_ground_leaves_a_texture_for_the_fog_of_war(self):
        """#13228: a material may have five textures, and the live fog of war is one of them."""
        read = lambda path: (ROOT / path).read_text(encoding="utf-8")  # noqa: E731
        look, shaders = read("apps/viewer/src/land_look.cpp"), read("apps/viewer/src/land_look_shaders.hpp")
        piece = lambda name: re.search(rf'{name} = R"GODOT\((.*?)\)GODOT"', shaders, re.DOTALL).group(1)  # noqa: E731
        samplers = lambda text: re.findall(r"^\s*uniform sampler2D(?:Array)? (\w+)", text, re.MULTILINE)  # noqa: E731
        limit = int(re.search(r"portable_material_samplers = (\d+)U", read("include/eawr/presentation/renderer.hpp")).group(1))
        self.assertEqual(samplers(read("src/presentation/godot/land_fog_shader.hpp")), ["eawr_fog_texture"])
        body = look[look.index("std::string terrain_shader("):look.index("std::string track_shader(")]
        grounds = [branch for branch in re.split(r"shader = \"shader_type spatial", body)[1:]]
        self.assertEqual(len(grounds), 3)
        for ground in grounds:
            pieces = re.findall(r"shader \+= (\w+);", ground)
            self.assertEqual("relief_functions" in pieces, "relief_layer_table" in pieces)
            used = samplers(ground) + [name for part in pieces for name in samplers(piece(part))]
            self.assertEqual(len(used), len(set(used)), used)
            self.assertLess(len(used), limit, used)

    def test_a_layer_finds_its_picture_through_the_layer_table(self):
        shaders = (ROOT / "apps/viewer/src/land_look_shaders.hpp").read_text(encoding="utf-8")
        self.assertEqual(shaders.count("textureGrad(eawr_layers, vec3(uv, picture)"), 2, "the plain and the relief ground")
        self.assertEqual(shaders.count("(eawr_layers,"), 2, "and nothing else reads the pictures")

    def test_compressed_colours_are_the_default(self):
        read = lambda name: (ROOT / "apps/viewer/src" / name).read_text(encoding="utf-8")  # noqa: E731
        self.assertIn("ground_colours{GodotRenderer::TextureArrayStorage::blocks};", read("map_mode_types.hpp"))
        self.assertIn('get_environment("EAWR_GROUND_COLOURS") == String("unpacked")', read("map_mode_ready.cpp"))

    def test_only_the_colours_share_by_equal_content(self):
        """The reliefs' compression is decided from how many there are of each kind, so they share by name alone."""
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        calls = re.findall(r"TerrainMaterial::(\w+)_texture, lookup, image_threads, .*?\n    \}, Sharing::(\w+)\);", look, re.DOTALL)
        self.assertEqual(calls, [("secondary", "names"), ("primary", "pictures")])

    def test_the_relief_is_the_default(self):
        read = lambda name: (ROOT / "apps/viewer/src" / name).read_text(encoding="utf-8")  # noqa: E731
        self.assertIn("bool ground_relief{true};", read("map_mode_types.hpp"))
        self.assertIn('get_environment("EAWR_GROUND_RELIEF") != String("off");', read("map_mode_ready.cpp"))

    def test_relief_shader_follows_the_rules(self):
        shaders = (ROOT / "apps/viewer/src/land_look_shaders.hpp").read_text(encoding="utf-8")
        relief = shaders[shaders.index("relief_functions = "):shaders.index("dome_shader = ")]
        self.assertIn(".rgb * 2.0 - 1.0;", relief)
        self.assertIn("clamp(dot(relief, leaned_half), 0.0, 1.0), 16.0)", relief)
        self.assertIn("min(eawr_light_specular, vec3(1.0))", relief)
        self.assertIn("min(eawr_light_diffuse, vec3(1.0))", relief)
        self.assertIn("* highlight) * cloud, 0.0, 1.0);", relief)  # GRL-08: the clouds first, then the limit
        self.assertEqual(relief.count("eawr_cloud_shadow()"), 1)
        look = (ROOT / "apps/viewer/src/land_look.cpp").read_text(encoding="utf-8")
        self.assertIn("lit && relief ? cloud_layer_source::Terms::own : cloud_layer_source::Terms::lit_colour", look)
        for name in ("leaned_light", "leaned_half"):  # GRL-06: blended from the corners, not made unit length again
            self.assertRegex(relief, rf"vec3 {name} = eawr_leaned\(\w+, u_direction, v_direction, corners\);")
        ready = (ROOT / "apps/viewer/src/map_mode_ready_terrain.cpp").read_text(encoding="utf-8")
        self.assertIn("draws_ground_relief() ? terrain_relief_shader : terrain_lit_shader", ready)


@unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_GODOT_EXECUTABLE"),
                     "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_GODOT_EXECUTABLE to run the ground layers")
class GroundLayerGraphical(unittest.TestCase):
    def colours(self, green_marked: bool):
        """The drawn colour at positions along the map, in cells from the map's edge."""
        return self.draw(lambda root: write_fixture_root(root, green_marked),
                         (5.0, 9.7, 10.2, 10.5, 10.8, 15.0, 20.2, 20.5, 20.8, 25.0))[0]

    def draw(self, write, cells, *extra: str):
        from PIL import Image

        with tempfile.TemporaryDirectory(prefix="eawr-map-ground-layers-") as temporary:
            path = pathlib.Path(temporary)
            root = write(path / "game")
            report, capture = path / "ground.json", path / "ground.png"
            command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(ROOT / "apps/viewer/project"), "--",
                       "--eawr-map", star.MAP_LOGICAL_PATH, "--eawr-game-root", str(root), "--eawr-map-view", "overview",
                       "--eawr-report", str(report), "--eawr-capture", str(capture), *extra]
            result = python_helpers.run_viewer(command, cwd=ROOT, timeout=300)
            self.assertTrue(report.is_file(), result.stdout)
            data = python_helpers.read_json(report)
            self.assertEqual(result.returncode, 0, data.get("failure") or result.stdout)
            self.assertEqual(data["terrain"]["blend"]["layers"], 3)
            image = Image.open(capture).convert("RGB")
            self.picture = image.tobytes()
            camera, middle = data["capture_identity"]["camera"], (base.TERRAIN_HEIGHT - 1) / 2 * CELL
            return {cell: image.getpixel(pixel_of(camera, image.size, cell * CELL, middle))
                    for cell in cells}, data

    def test_relief_leans_the_sun_and_is_on_by_default(self):
        lit = ("--eawr-environment", "map", "--eawr-lighting", "sh", "--eawr-shadows", "off", "--eawr-bloom", "off", *UNPACKED)
        # The middle of a texture repeat (5 cells): enlarging a small texture for the array brightens its first texels.
        cells = (7.5, 17.5, 27.5)
        plain, off = self.draw(write_relief_root, cells, *lit, "--eawr-ground-relief", "off")
        self.assertFalse(off["terrain"]["blend"]["relief"]["drawn"])
        for cell in cells[1:]:
            self.assertLessEqual(max(abs(a - b) for a, b in zip(plain[cells[0]], plain[cell])), 2, plain)
        seen, on = self.draw(write_relief_root, cells, *lit)
        # Three small uncompressed files: compressing them would load slower than unpacking, so they stay as they are.
        self.assertEqual(on["terrain"]["blend"]["relief"],
                         {"drawn": True, "textures": 3, "edge": 4, "flat_layers": 1, "compressed": False, "refused": ""})
        # A map that names no relief texture loads as well, and its ground looks like the layer without one (GRL-03).
        flat, none = self.draw(lambda root: write_relief_root(root, reliefs=()), cells, *lit)
        relief = none["terrain"]["blend"]["relief"]
        self.assertEqual((relief["drawn"], relief["textures"], relief["flat_layers"], relief["refused"]), (True, 1, 3, ""))
        for cell in cells:
            self.assertLessEqual(max(abs(a - b) for a, b in zip(flat[cell], seen[cells[2]])), 1, f"{flat} {seen}")
        # A card that refuses one of the relief's two textures gets the ground of the switch off, the map loads, and both are
        # gone from the card, also the one that was made.
        held = lambda report: [(kind, report["gpu_memory"]["current"][kind]["live"],  # noqa: E731
                                report["gpu_memory"]["current"][kind]["live_bytes"]) for kind in ("textures", "texture_arrays")]
        self.assertNotEqual(held(on), held(off), "the counters see the relief")
        for value, name in (("refused", "terrain-reliefs"), ("refused-normals", "terrain-corner-normals")):
            with self.subTest(value):
                without, refused = self.draw(write_relief_root, cells, *lit, "--eawr-ground-relief", value)
                self.assertFalse(refused["terrain"]["blend"]["relief"]["drawn"])
                self.assertIn(name, refused["terrain"]["blend"]["relief"]["refused"])
                self.assertEqual(without, plain)
                self.assertEqual(held(refused), held(off))
        # GRL-02: between two pieces of flat ground only n . L differs, so their difference is the sun's part alone.
        light = on["lighting"]["environment"]["lights"][0]
        toward = on["lighting"]["toward_light_render_basis"]  # U runs along render +x, the ground's normal along +y
        facing = [max(0.0, x * toward[0] + z * toward[1]) for x, z in ((LEAN, 0.8), (-LEAN, 0.8), (0.0, 1.0))]
        self.assertGreater(abs(facing[0] - facing[1]), 0.1, "the fixture's sun stands across the lean")
        fog = on["distance_fog"]
        self.assertFalse(fog["enabled"], "the fixture has no distance fog")
        for other in (1, 2):
            for channel in range(3):
                expected = 2.0 * GREY * (facing[0] - facing[other]) * min(1.0, light["color"][channel] * light["intensity"])
                self.assertAlmostEqual(seen[cells[0]][channel] - seen[cells[other]][channel], expected, delta=3.0,
                                       msg=f"{seen} {facing}")

    def test_the_highlight_has_the_strength_of_the_rule(self):
        """GRL-02 and GRL-07: the texture's alpha x saturate(n . H)^16 x the sun's highlight colour, ended at 1, x the layer's."""
        lit = ("--eawr-environment", "map", "--eawr-lighting", "sh", "--eawr-shadows", "off", "--eawr-bloom", "off", *UNPACKED)
        cells, colour = (7.5, 17.5, 27.5), (0.5, 0.35, 0.2)
        dull, _ = self.draw(lambda root: write_relief_root(root, highlight=colour), cells, *lit)
        shiny, report = self.draw(lambda root: write_relief_root(root, highlight=colour, alpha=255), cells, *lit)
        self.assertTrue(report["terrain"]["blend"]["relief"]["drawn"])
        toward, eye = report["lighting"]["toward_light_render_basis"], report["capture_identity"]["camera"]["position"]
        unit = lambda a: [value / math.sqrt(sum(part * part for part in a)) for value in a]  # noqa: E731
        middle, strengths = (base.TERRAIN_HEIGHT - 1) / 2 * CELL, []
        for cell, (lean, upward) in zip(cells, ((LEAN, 0.8), (-LEAN, 0.8), (0.0, 1.0))):
            to_eye = unit([eye[0] - cell * CELL, eye[1], eye[2] + middle])
            half = unit([a + b for a, b in zip(to_eye, unit(toward))])  # U runs along render +x, the ground's normal along +y
            strengths.append(max(0.0, lean * half[0] + upward * half[1]) ** 16)
            for channel in range(3):
                # The fixture's sun has a highlight colour of 2, which counts as 1.
                expected = 255.0 * strengths[-1] * colour[channel]
                self.assertAlmostEqual(shiny[cell][channel] - dull[cell][channel], expected, delta=4.0, msg=f"{cell} {shiny} {dull} {strengths}")
        self.assertGreater(max(strengths), 0.3, "one of the three grounds shines")
        self.assertLess(min(strengths), 0.5 * max(strengths), "and the relief decides which")

    def test_a_compressed_relief_draws_what_the_unpacked_one_draws(self):
        lit = ("--eawr-environment", "map", "--eawr-lighting", "sh", "--eawr-shadows", "off", "--eawr-bloom", "off")
        cells = (7.5, 17.5, 27.5)
        write = lambda root: write_relief_root(root, bc3_bytes)  # noqa: E731
        packed, on = self.draw(write, cells, *lit)
        self.assertEqual(on["terrain"]["blend"]["relief"],
                         {"drawn": True, "textures": 3, "edge": 16, "flat_layers": 1, "compressed": True, "refused": ""})
        unpacked, other = self.draw(write, cells, *lit, "--eawr-ground-relief", "unpacked")
        self.assertFalse(other["terrain"]["blend"]["relief"]["compressed"])
        self.assertTrue(other["terrain"]["blend"]["relief"]["drawn"])
        self.assertGreater(max(abs(a - b) for a, b in zip(packed[cells[0]], packed[cells[1]])), 5, "the relief shows")
        for cell, delta in zip(cells, (1, 1, 4)):  # the flat texture is compressed here, the two files are copied
            for a, b in zip(packed[cell], unpacked[cell]):
                self.assertAlmostEqual(a, b, delta=delta, msg=f"{packed} {unpacked}")

    def test_layers_that_share_a_picture_keep_their_own_size_turn_and_tint(self):
        """#12877: one copy on the card, and not a pixel of the ground changes."""
        cells = tuple(start + step / 2 for start in (1.0, 12.0, 22.0) for step in range(16))
        lit = ("--eawr-environment", "map", "--eawr-lighting", "sh", "--eawr-shadows", "off", "--eawr-bloom", "off")
        for extra in ((), lit):
            # Unpacked: whether a set is compressed depends on how many pictures it has, and three and one are not the same set.
            extra = (*extra, *UNPACKED)
            with self.subTest(relief=len(extra) > len(UNPACKED)):
                apart, own = self.draw(lambda root: write_shared_root(root, False), cells, *extra)
                before = self.picture
                together, one = self.draw(lambda root: write_shared_root(root, True), cells, *extra)
                self.assertEqual((own["terrain"]["blend"]["layer_textures"], one["terrain"]["blend"]["layer_textures"]), (3, 1))
                self.assertEqual(one["terrain"]["blend"]["relief"]["drawn"], len(extra) > len(UNPACKED))
                self.assertEqual(together, apart)
                self.assertEqual(self.picture, before)
        # Without lights: the first layer shows its wide stripes, the second one four times as many and redder, the third one, a quarter
        # turn round, none along this line and bluer.
        ground = [[apart_unlit[cell] for cell in cells[part * 16:part * 16 + 16]] for apart_unlit in [self.draw(
            lambda root: write_shared_root(root, True), cells, *UNPACKED)[0]] for part in range(3)]
        edges = [sum((a[2] > 60 * k) != (b[2] > 60 * k) for a, b in zip(line, line[1:])) for line, k in zip(ground, (2.0, 1.0, 2.0))]
        self.assertGreater(edges[1], edges[0], ground)
        self.assertGreater(edges[0], edges[2], ground)
        self.assertEqual(edges[2], 0, ground)
        for line, brighter, darker in ((ground[1], 0, 2), (ground[2], 2, 0)):
            self.assertTrue(all(pixel[brighter] > pixel[darker] + 10 for pixel in line), ground)

    def test_compressed_colours_draw_what_the_unpacked_ones_draw(self):
        def write(root: pathlib.Path) -> pathlib.Path:
            write_fixture_root(root, False)
            for name, colour in TEXTURES:
                (root / "GameData" / "Data" / "Art" / "Textures" / f"{name}.dds").write_bytes(bc3_bytes(colour, 64))
            return root

        cells = (5.0, 10.5, 15.0, 20.5, 25.0)
        unpacked, off = self.draw(write, cells, *UNPACKED)
        self.assertFalse(off["terrain"]["blend"]["layers_compressed"])
        packed, on = self.draw(write, cells)
        self.assertTrue(on["terrain"]["blend"]["layers_compressed"], "the default")
        for cell in cells:
            self.assertLessEqual(max(abs(a - b) for a, b in zip(packed[cell], unpacked[cell])), 1, f"{packed} {unpacked}")
        held = [report["gpu_memory"]["current"]["texture_arrays"]["live_bytes"] for report in (off, on)]
        self.assertGreater(held[0], 3 * held[1], "a quarter of the memory")

    def test_a_marked_texture_ends_on_the_cell_line(self):
        plain, marked = self.colours(False), self.colours(True)
        for seen in (plain, marked):  # away from the seams both show the plain textures
            for cell, channel in ((5.0, 0), (15.0, 1), (25.0, 2)):
                self.assertGreaterEqual(seen[cell][channel], 150, seen)
                self.assertLessEqual(max(value for index, value in enumerate(seen[cell]) if index != channel), 10, seen)
        # The seam cell runs from 10 to 11. An ordinary texture fades over it, a marked one fills it.
        self.assertGreater(plain[10.2][0], plain[10.2][1], plain)
        self.assertLess(plain[10.8][0], plain[10.8][1], plain)
        self.assertGreaterEqual(min(plain[10.5][:2]), 50, plain)
        self.assertLessEqual(max(marked[9.7][1:]), 10, marked)
        for cell in (10.2, 10.5, 10.8):
            self.assertGreaterEqual(marked[cell][1], 150, marked)
            self.assertLessEqual(marked[cell][0], 10, marked)
        # The next texture is not marked and lies above: it still fades over the marked one.
        self.assertGreaterEqual(min(marked[20.5][1:]), 50, marked)
        self.assertGreater(marked[20.2][1], marked[20.2][2], marked)
        self.assertLess(marked[20.8][1], marked[20.8][2], marked)
