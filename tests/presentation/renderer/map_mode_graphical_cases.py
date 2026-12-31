"""Cases for test_map_mode; collected by its legacy facade."""

from map_mode_test_support import (
    FAMILIES, FIXTURE, FORBIDDEN, Image,
    LAND_RUNTIME_PATH, LAND_RUNTIME_ROLE, MapModeRunner, REFERENCE_MAPS,
    ROOT, UNRESOLVED, evidence_frame, expected_default_sh_coefficients,
    fixture_bytes, install_fixture, json, math,
    mode_source, os, pathlib, pinned_reference,
    re, scene_bloom_reference, scene_fixture, source_text,
    struct, subprocess, sys, tempfile,
    unittest,
)


class MapModeGraphicalCases:
    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT")
        and Image, "set the graphical Godot variables and install Pillow")
    def test_land_bloom_matches_the_retail_pass(self):
        """#201: the capture blooms like a CPU run of SceneBloom.fx over the unbloomed frame."""
        land = pinned_reference("m1_reference", "land")
        with tempfile.TemporaryDirectory(prefix="eawr-map-bloom-") as temporary:
            output = pathlib.Path(temporary)
            results = {state: self._run(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]), land["logical_path"],
                                        output / f"{state}.json",
                                        ("--eawr-lighting", "sh", "--eawr-bloom", state,
                                         "--eawr-capture", str(output / f"{state}.png")))
                       for state in ("off", "on")}
            self.assertEqual(results["off"]["scene_bloom"]["status"], "off")
            bloom = results["on"]["scene_bloom"]
            self.assertEqual((bloom["status"], bloom["source"]), ("on", "environment 0"))
            # Environment 0 of _mp_land_naboo (Sunrise_Clear), minis 0x23, 0x24 and 0x28.
            self.assertEqual((bloom["strength"], bloom["cutoff"], bloom["size"]), (1.0, 0.9, 1.0))

            off = Image.open(output / "off.png").convert("RGB")
            frame, bloomed = off.tobytes(), Image.open(output / "on.png").convert("RGB").tobytes()
            width, height = off.size
            target = scene_bloom_reference.bloom_target(frame, width, height, bloom["cutoff"], bloom["size"])
            samples = close = changed = 0
            worst = 0.0
            for y in range(1, height, 4):
                for x in range(1, width, 4):
                    expected = scene_bloom_reference.combine(frame, width, height, target, bloom["strength"], x, y)
                    index = (y * width + x) * 3
                    error = max(abs(bloomed[index + channel] - expected[channel] * 255.0) for channel in range(3))
                    worst = max(worst, error)
                    samples += 1
                    close += error <= 2.5
                    changed += max(abs(bloomed[index + channel] - frame[index + channel]) for channel in range(3)) > 2
            self.assertGreater(changed * 20, samples, "bloom changes at least 5% of the frame")
            self.assertGreaterEqual(close, samples * 0.995, f"worst error {worst:.1f} levels")


    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT")
        and Image, "set the graphical Godot variables and install Pillow")
    def test_naboo_ribbons_obey_fully_hidden_map_fog(self):
        land = pinned_reference("m1_reference", "land")
        with tempfile.TemporaryDirectory(prefix="eawr-map-water-fog-") as temporary:
            output = pathlib.Path(temporary)
            grid = output / "hidden.eawr-fog"
            scale = 1 << 24
            payload = struct.pack("<8sIIIIqqqqIQQ", b"EAWRFOG\0", 1, 0, 64, 64,
                                  0, 0, 80 * scale, 80 * scale, 1, 1, 4096) + bytes(4096)
            grid.write_bytes(payload)
            import hashlib
            capture = output / "hidden.png"
            report = self._run(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]),
                               land["logical_path"], output / "hidden.json",
                               ("--eawr-map-zoom", "0.32", "--eawr-map-target", "2750,3300",
                                "--eawr-fog-grid", str(grid), "--eawr-fog-sha256",
                                hashlib.sha256(payload).hexdigest(), "--eawr-fog-team", "0",
                                "--eawr-fog-revision", "1", "--eawr-fog-tick", "1",
                                "--eawr-capture", str(capture)),
                               allowed_failure="tactical capture is flat: nothing distinguishable was drawn")
            self.assertEqual(report["water"]["rivers_drawn"], 4)
            self.assertEqual(report["fog"]["renderer"]["attached_consumers"],
                             report["fog"]["renderer"]["declared_consumers"])
            self.assertGreater(report["fog"]["renderer"]["attached_consumers"], 547)
            self.assertEqual(Image.open(capture).convert("RGB").getextrema(),
                             ((0, 0), (0, 0), (0, 0)))


    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
        "set the graphical Godot variables and installed FoC root")
    def test_family_zero_maps_keep_authored_group_counts(self):
        expected = {
            "_land_planet_bespin_01": (4, 0),
            "_land_planet_utapau_01": (18, 0),
            "_mp_land_bespin": (4, 0),
            "_mp_land_naboo": (4, 0),
            "_mp_land_utapau": (18, 0),
            "um01_a_crimelord_unleashed": (8, 0),
            "um04_visions_of_the_past": (65, 0),
            "um11_raiders_of_the_lost_holocron": (231, 42),
        }
        with tempfile.TemporaryDirectory(prefix="eawr-family-zero-") as temporary:
            output = pathlib.Path(temporary)
            for name, (count, water_count) in expected.items():
                with self.subTest(map=name):
                    report = self._run(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]),
                                       f"data/art/maps/{name}.ted", output / f"{name}.json",
                                       ("--eawr-map-view", "overview"),
                                       allowed_failure="a resolved skydome drew nothing outside the terrain footprint")
                    self.assertEqual(report["water"]["plane_family"], 0)
                    self.assertFalse(report["water"]["plane_drawn"])
                    self.assertEqual(report["water"]["rivers_drawn"], count)
                    self.assertEqual(report["water"]["water_decoration_tracks_drawn"], water_count)
                    self.assertEqual(report["water"]["terrain_tracks_drawn"], count - water_count)


    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
        "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_EAW_GAME_ROOT for the ice and lava views")
    def test_ice_and_lava_have_the_original_colours_by_default(self):
        """LWD-21, LWD-22: the mean colour of a patch, against the original at the same place and light. A program that is refused
        falls back to the even sheet, whose colours are far outside (136, 141, 215 for this ice, 144, 28, 2 for this lava)."""
        views = {
            # map, camera target, family, patch in the 1280 x 720 picture, the original's mean, tolerance
            "ice": ("_land_planet_ilum_02", "2600,250", 3, (500, 150, 1200, 400), (183, 205, 212), 12),
            "lava": ("_land_planet_mustafar_01", "4100,1850", 2, (560, 200, 1120, 340), (184, 39, 1), 20),
        }
        with tempfile.TemporaryDirectory(prefix="eawr-map-ice-lava-") as temporary:
            for name, (map_name, target, family, box, original, tolerance) in views.items():
                with self.subTest(name):
                    capture = pathlib.Path(temporary) / f"{name}.png"
                    report = self._run(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]), f"data/art/maps/{map_name}.ted",
                                       pathlib.Path(temporary) / f"{name}.json",
                                       ("--eawr-map-view", "tactical", "--eawr-map-target", target, "--eawr-map-zoom", "1",
                                        "--eawr-environment", "map", "--eawr-environment-record", "1", "--eawr-lighting", "sh",
                                        "--eawr-map-water-time", "10", "--eawr-capture", str(capture)),
                                       allowed_failure="no drawn placement projects into the capture")
                    self.assertEqual(report["water"]["plane_family"], family)
                    self.assertEqual(report["water"]["plane_look"], "0", report["water"]["cause"])
                    self.assertFalse(report["water"]["mirror_drawn"])
                    image = Image.open(capture).convert("RGB")
                    self.assertEqual(image.size, (1280, 720))
                    patch = image.crop(box).tobytes()
                    mean = [sum(patch[channel::3]) / (len(patch) // 3) for channel in range(3)]
                    for channel in range(3):
                        self.assertAlmostEqual(mean[channel], original[channel], delta=tolerance, msg=f"{name}: {mean}")

    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
        "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_EAW_GAME_ROOT for the mirror picture of the water")
    def test_the_mirror_picture_is_drawn_only_with_water_in_view(self):
        """LWD-14: no extra camera pass where the camera sees no tile of the water (Honoghr, a lake and a dry place beside it)."""
        with tempfile.TemporaryDirectory(prefix="eawr-map-mirror-") as temporary:
            for name, target, drawn in (("lake", "2680,2320", True), ("dry", "1300,900", False)):
                with self.subTest(name):
                    capture = pathlib.Path(temporary) / f"{name}.png"
                    report = self._run(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]), "data/art/maps/_mp_land_honoghr.ted",
                                       pathlib.Path(temporary) / f"{name}.json",
                                       ("--eawr-map-view", "tactical", "--eawr-map-target", target, "--eawr-map-zoom", "1",
                                        "--eawr-environment", "map", "--eawr-lighting", "sh", "--eawr-map-water", "2",
                                        "--eawr-map-water-time", "10", "--eawr-capture", str(capture)),
                                       allowed_failure="sh and hemisphere terrain shading is degenerate or identical")
                    self.assertEqual(report["water"]["plane_look"], "2", report["water"]["cause"])
                    self.assertGreater(report["water"]["plane_pieces"], 20)
                    self.assertEqual(report["water"]["mirror_drawn"], drawn)

    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
        "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_EAW_GAME_ROOT for the default of the water")
    def test_water_has_the_mirror_picture_by_default_and_waves_when_it_is_refused(self):
        """The default is step 2. A graphics card that refuses the mirror picture, or a tile of the water before or after its upload,
        gets the picture of step 1. The map loads, and nothing of the refused step stays on the card."""
        captures, held = {}, {}
        with tempfile.TemporaryDirectory(prefix="eawr-map-water-default-") as temporary:
            for name, water, look in (("default", (), "2"), ("two", ("--eawr-map-water", "2"), "2"),
                                      ("one", ("--eawr-map-water", "1"), "1"), ("refused", ("--eawr-map-water", "refused"), "1"),
                                      ("refused-tile", ("--eawr-map-water", "refused-tile"), "1"),
                                      ("refused-setup", ("--eawr-map-water", "refused-setup"), "1")):
                with self.subTest(name):
                    capture = pathlib.Path(temporary) / f"{name}.png"
                    report = self._run(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]), "data/art/maps/_mp_land_honoghr.ted",
                                       pathlib.Path(temporary) / f"{name}.json",
                                       ("--eawr-map-view", "tactical", "--eawr-map-target", "2680,2320", "--eawr-map-zoom", "1",
                                        "--eawr-environment", "map", "--eawr-lighting", "sh", *water,
                                        "--eawr-map-water-time", "10", "--eawr-capture", str(capture)),
                                       allowed_failure="sh and hemisphere terrain shading is degenerate or identical")
                    self.assertEqual(report["water"]["plane_look"], look, report["water"]["cause"])
                    self.assertEqual(report["water"]["mirror_drawn"], look == "2")
                    captures[name] = Image.open(capture).convert("RGB").tobytes()
                    memory = report["gpu_memory"]["current"]
                    held[name] = [(kind, memory[kind]["live"], memory[kind]["live_bytes"]) for kind in ("textures", "meshes")]
        self.assertEqual(captures["default"], captures["two"])
        for name in ("refused", "refused-tile", "refused-setup"):
            self.assertEqual(captures[name], captures["one"], name)
            self.assertEqual(held[name], held["one"], name)
        self.assertNotEqual(captures["default"], captures["one"])

    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT")
        and Image, "set the graphical Godot variables and install Pillow for see-through surfaces in the mirror picture")
    def test_the_mirror_picture_starts_white(self):
        """LWD-18: over white, a surface that only adds light darkens nothing, and a half see-through one mixes with white. A house in a
        lake has all three kinds: a glowing globe, see-through walks and a solid frame. Each is drawn alone, from a low camera."""
        sys.path.insert(0, str(ROOT))
        from tools.inventory.census_catalog import Catalog
        import xml.etree.ElementTree as ET
        root = os.environ["EAWR_EAW_GAME_ROOT"]
        catalog = Catalog(root)
        model = "data/art/models/nb_gunga_building.alo"
        cameras, _ = catalog.read("data/xml/tacticalcameras.xml")
        for row in next(row for row in cameras if row.get("Name", "").casefold() == "land_mode"):
            if row.tag in ("Pitch_Min", "Pitch_Max", "Pitch_Default", "Pitch_When_Zoomed_In"):
                row.text = "20"
            elif row.tag == "Use_Splines":
                row.text = "False"

        def leaves(data, start, end, path=()):
            while start + 8 <= end:
                kind, size = struct.unpack_from("<II", data, start)
                body, stop = start + 8, start + 8 + (size & 0x7FFFFFFF)
                if size >> 31:
                    yield from leaves(data, body, stop, (*path, (kind, start)))
                else:
                    yield (*path, (kind, start)), body, stop
                start = stop

        def house(effect):
            """The model with the meshes of one effect only. Its see-through ones shine by themselves and have no highlight."""
            data = bytearray(catalog.corpus.read_effective("foc", model).data)
            hidden, effects = {}, {}
            for path, body, stop in leaves(data, 0, len(data)):
                if path[0][0] != 0x400:
                    continue
                if path[-1][0] == 0x402:
                    hidden[path[0]] = body + 32
                elif path[-1][0] == 0x10101:
                    effects.setdefault(path[0], set()).add(bytes(data[body:stop]).split(b"\0")[0].decode("ascii").casefold())
                elif path[-1][0] == 0x10106 and effect == "meshalphagloss.fx":
                    for name, value in ((b"Emissive", 1.0), (b"Specular", 0.0)):
                        if bytes(data[body + 2:stop]).startswith(name + b"\0"):
                            struct.pack_into("<4f", data, stop - 16, value, value, value, 0.0)
            shown = [mesh for mesh, names in effects.items() if effect in names]
            self.assertTrue(shown or not effect, effect)
            for mesh, place in hidden.items():
                if mesh not in shown:
                    struct.pack_into("<I", data, place, 1)
            return bytes(data)

        def sheet(level, alpha):
            """A texture of one colour, 4 x 4, 32 bits."""
            header = struct.pack("<7I44x8I5I", 124, 0x100F, 4, 4, 16, 0, 0, 32, 0x41, 0, 32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000, 0x1000, 0, 0, 0, 0)
            return b"DDS " + header + bytes((level, level, level, alpha)) * 16

        # Only the mirrored house is in this part of the picture: below the platform and beside its legs.
        box, pictures = (560, 395, 720, 515), {}
        above, seen = (540, 170, 740, 330), {}  # the house itself
        with tempfile.TemporaryDirectory(prefix="eawr-map-mirror-white-") as temporary:
            for name, effect, texture in (("nothing", "", None), ("glow", "nebula.fx", None), ("solid", "meshbumpcolorize.fx", None),
                                          ("black", "meshalphagloss.fx", (0, 255)), ("half black", "meshalphagloss.fx", (0, 128)),
                                          ("half white", "meshalphagloss.fx", (255, 128))):
                mod = pathlib.Path(temporary) / f"mod {name}"
                files = {model: house(effect), "data/xml/tacticalcameras.xml": ET.tostring(cameras, encoding="utf-8", xml_declaration=True)}
                if texture:
                    files["data/art/textures/nb_gunga_building.dds"] = sheet(*texture)
                for path, content in files.items():
                    (mod / path).parent.mkdir(parents=True, exist_ok=True)
                    (mod / path).write_bytes(content)
                capture = pathlib.Path(temporary) / f"{name}.png"
                # Without shadows the viewer's own check allows no changed pixel beside the objects, and their mirror pictures are such.
                report = self._run(pathlib.Path(root), "data/art/maps/_land_planet_naboo_02.ted", pathlib.Path(temporary) / f"{name}.json",
                                   ("--eawr-mod-root", str(mod), "--eawr-populate", "--eawr-map-view", "tactical",
                                    "--eawr-map-target", "2948,1944", "--eawr-map-zoom", "1",
                                    "--eawr-environment", "map", "--eawr-lighting", "sh", "--eawr-shadows", "off", "--eawr-map-effects", "off",
                                    "--eawr-map-water-time", "10", "--eawr-capture", str(capture)),
                                   allowed_failure="adding units changed pixels outside every unit's projected bounds")
                self.assertTrue(report["water"]["mirror_drawn"], report["water"]["cause"])
                picture = Image.open(capture).convert("RGB")
                pictures[name] = list(picture.crop(box).getdata())
                seen[name] = list(picture.crop(above).getdata())

        def darker(name):
            """By how much each pixel is darker than without the house, in the channel that lost most."""
            return [max(a - b for a, b in zip(empty, pixel)) for empty, pixel in zip(pictures["nothing"], pictures[name])]
        lost = {name: darker(name) for name in pictures}
        # Each kind stands there, in the direct view: in the water white over white may look like nothing at all.
        for name in pictures:
            changed = sum(max(abs(a - b) for a, b in zip(empty, pixel)) > 30 for empty, pixel in zip(seen["nothing"], seen[name]))
            self.assertTrue(name == "nothing" or changed > 1000, f"{name}: {changed}")
        for name in ("glow", "half white"):
            self.assertLessEqual(max(lost[name]), 2, name)
        self.assertGreater(sum(value > 20 for value in lost["solid"]), 1000)
        covered = [index for index, value in enumerate(lost["black"]) if value > 30]
        self.assertGreater(len(covered), 1000)
        self.assertGreater(max(lost["black"]), 90)  # the scene's bloom, which has no place here (LWD-16), left 30
        share = sum(lost["half black"][index] for index in covered) / sum(lost["black"][index] for index in covered)
        self.assertTrue(0.4 < share < 0.85, share)  # one layer takes half of the light, two take three quarters

    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
        "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_EAW_GAME_ROOT for the holes in the ground")
    def test_holes_in_the_ground_show_the_sky(self):
        """LWD-24: the orange sky stands in the holes of the two cloud cities. The water plane of the second lies below them and
        is never seen: no step of it may hide the sky, also none that writes depth (LSD-09)."""
        views = {
            # map, camera target, water, places in the 1280 x 720 picture
            "bespin": ("_land_planet_bespin_01", "2600,3200", "standard", ((1100, 560), (1200, 660))),
            "cloud city": ("um07_cloud_city_conflict", "1110,1140", "standard", ((416, 524), (860, 524))),
            "cloud city, step 1": ("um07_cloud_city_conflict", "1110,1140", "1", ((416, 524), (860, 524))),
            "cloud city, step 0": ("um07_cloud_city_conflict", "1110,1140", "0", ((416, 524), (860, 524))),
        }
        with tempfile.TemporaryDirectory(prefix="eawr-map-holes-") as temporary:
            for name, (map_name, target, water, places) in views.items():
                with self.subTest(name):
                    capture = pathlib.Path(temporary) / f"{name}.png"
                    # The viewer's own check of the ground's light finds too little ground beside a hole.
                    self._run(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]), f"data/art/maps/{map_name}.ted",
                              pathlib.Path(temporary) / f"{name}.json",
                              ("--eawr-map-view", "tactical", "--eawr-map-target", target, "--eawr-map-zoom", "1",
                               "--eawr-environment", "map", "--eawr-lighting", "sh", "--eawr-map-water", water,
                               "--eawr-map-water-time", "10", "--eawr-capture", str(capture)),
                              allowed_failure="sh and hemisphere terrain shading is degenerate or identical")
                    image = Image.open(capture).convert("RGB")
                    for x, y in places:
                        patch = image.crop((x - 6, y - 6, x + 6, y + 6)).tobytes()
                        red, green, blue = (sum(patch[channel::3]) / 144 for channel in range(3))
                        self.assertGreater(red, 170, f"{name} at {x},{y}: {red, green, blue}")
                        self.assertGreater(red - blue, 90, f"{name} at {x},{y}: {red, green, blue}")


    @unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"),
                         "set EAWR_GODOT_VIEWER_RUNTIME_TEST for graphical MapMode checks")
    def test_water_capture_time_rejects_nonfinite_input(self):
        with tempfile.TemporaryDirectory(prefix="eawr-map-water-time-") as temporary:
            root = scene_fixture.write_fixture_root(pathlib.Path(temporary))
            report = pathlib.Path(temporary) / "invalid.json"
            completed = subprocess.run(
                [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(ROOT / "apps/viewer/project"), "--",
                 "--eawr-map", scene_fixture.MAP_LOGICAL_PATH, "--eawr-game-root", str(root),
                 "--eawr-report", str(report), "--eawr-map-water-time", "nan"],
                cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False)
            self.assertNotEqual(completed.returncode, 0)
            self.assertIn("--eawr-map-water-time expects a finite number",
                          json.loads(report.read_text(encoding="utf-8"))["failure"])


    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
        "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_EAW_GAME_ROOT for the FoC corpus run")
    def test_foc_reference_map_is_default_on_foc_install(self):
        land = pinned_reference("m1_reference", "land")
        with tempfile.TemporaryDirectory(prefix="eawr-map-foc-land-") as temporary:
            report = pathlib.Path(temporary) / "land.json"
            result = self._run(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]),
                               land["logical_path"], report)
            self.assertEqual(result["profile"], "foc")
            self.assertEqual(result["layers"], ["expansion", "base"])
            self.assertEqual(result["map"]["sha256"], land["sha256"])


    @unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"),
                         "set EAWR_GODOT_VIEWER_RUNTIME_TEST to run the graphical map mode")
    def test_synthetic_map_renders_terrain_where_terrain_is(self):
        with tempfile.TemporaryDirectory(prefix="eawr-map-mode-") as temporary:
            root = install_fixture(pathlib.Path(temporary))
            report = pathlib.Path(temporary) / "map.json"
            result = self._run(root, "data/art/maps/synthetic.ted", report)

            self.assertEqual(result["status"], "map_render_passed")
            self.assertEqual(result["map"]["kind"], "land")
            self.assertTrue(result["map"]["semantic_complete"])
            self.assertEqual(result["terrain"]["chunks"], 1)
            self.assertEqual(result["terrain"]["uploaded_surfaces"], 2)
            # 32x24 cells, four corners each, two triangles each.
            self.assertEqual(result["terrain"]["vertices"], 32 * 24 * 4)
            self.assertEqual(result["terrain"]["triangles"], 32 * 24 * 2)

            slots = result["material_slots"]
            self.assertEqual(len(slots), 2)
            self.assertEqual(slots[0]["effect_program"], "TerrainRenderBump.fx")
            self.assertEqual(slots[0]["effect_technique"], "nobump")
            self.assertEqual(slots[1]["effect_program"], "TerrainRenderBumpDual.fx")
            self.assertEqual(slots[1]["effect_technique"], "bump")
            self.assertEqual(sum(slot["cells"] for slot in slots), 32 * 24)
            for slot in slots:
                self.assertFalse(slot["legacy_route_supported"])

            # The fixture names a skydome object that resolves against no
            # catalog, so the mode must say so rather than skip it silently.
            self.assertEqual(result["skydome"]["object_id"], "EAWR_SYNTHETIC_SKYDOME")
            self.assertIn(result["skydome"]["status"],
                          {"object_not_in_catalog", "catalog_unavailable"})
            self.assertFalse(result["skydome"]["drawn"])

            evidence = result["evidence"]
            self.assertTrue(evidence["verified"])
            self.assertTrue(evidence["capture_sha256"])
            # Terrain covers its whole projected footprint, and with no skydome
            # nothing is drawn outside it.
            self.assertGreaterEqual(evidence["inside_footprint_coverage"], 0.95)
            self.assertLessEqual(evidence["outside_footprint_coverage"], 0.05)
            self.assertGreater(result["frame_time"]["milliseconds_per_frame"], 0.0)
            self.assertEqual(result["frame_time"]["timed_frames"], 120)


    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
        "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_EAW_GAME_ROOT for the read-only corpus run")
    def test_pinned_land_reference_map_renders(self):
        land = pinned_reference(LAND_RUNTIME_ROLE, "land", LAND_RUNTIME_PATH)
        with tempfile.TemporaryDirectory(prefix="eawr-map-mode-land-") as temporary:
            report = pathlib.Path(temporary) / "land.json"
            # The footprint evidence needs the top-down overview; the default
            # is the tactical view since P1-06 #27.
            result = self._run(
                pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]), land["logical_path"], report,
                ("--eawr-profile", "eaw", "--eawr-map-view", "overview"))

            self.assertEqual(result["status"], "map_render_passed")
            self.assertEqual(result["map"]["sha256"], land["sha256"])
            self.assertEqual(result["map"]["kind"], "land")
            width = land["checkpoint"]["terrain_width"]
            height = land["checkpoint"]["terrain_height"]
            # Every cell of the pinned grid is in exactly one surface.
            self.assertEqual(sum(slot["cells"] for slot in result["material_slots"]),
                             (width - 1) * (height - 1))
            self.assertEqual(len(result["material_slots"]),
                             land["checkpoint"]["terrain_materials"])
            self.assertEqual(result["terrain"]["triangles"], (width - 1) * (height - 1) * 2)

            # Every slot that carries cells and declares a diffuse texture
            # resolves it; an undeclared slot is reported, not hidden.
            used = [slot for slot in result["material_slots"] if slot["cells"] > 0]
            self.assertTrue(used)
            for slot in used:
                if slot["declared_primary"]:
                    self.assertTrue(slot["texture_resolved"], slot["declared_primary"])

            skydome = result["skydome"]
            self.assertEqual(skydome["status"], "drawn")
            self.assertTrue(skydome["object_id"])
            self.assertTrue(skydome["model_logical_path"].startswith("data/art/models/"))
            self.assertTrue(skydome["model_sha256"])

            evidence = result["evidence"]
            self.assertTrue(evidence["verified"])
            self.assertGreaterEqual(evidence["inside_footprint_coverage"], 0.95)
            # A skydome is authored for a ground-level view, so the claim is
            # that it drew outside the terrain footprint, not that it filled it.
            self.assertGreaterEqual(evidence["outside_footprint_coverage"], 0.10)
            self.assertEqual(result["water"]["status"], "approximate")
            self.assertTrue(result["water"]["cause"])


    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
        "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_EAW_GAME_ROOT for the read-only corpus run")
    def test_default_tactical_naboo_accounts_effects_outside_capture(self):
        land = pinned_reference("m1_reference", "land")
        with tempfile.TemporaryDirectory(prefix="eawr-map-naboo-tactical-") as temporary:
            report = pathlib.Path(temporary) / "naboo.json"
            capture = pathlib.Path(temporary) / "naboo.png"
            result = self._run(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]),
                               land["logical_path"], report,
                               ("--eawr-populate", "--eawr-lighting", "sh",
                                "--eawr-environment", "map", "--eawr-shadows", "on",
                                "--eawr-capture", str(capture)))
            self.assertEqual(result["status"], "map_render_passed")
            self.assertTrue(capture.is_file())
            self.assertEqual(result["water"]["rivers_drawn"], 4)
            self.assertFalse(result["water"]["plane_drawn"])
            self.assertEqual(result["capture_identity"]["view"], "tactical")
            self.assertEqual(result["populate"]["surfaces_failed"], 0)
            self.assertTrue(result["populate"]["evidence"]["verified"])
            particles = result["map_particles"]
            self.assertTrue(particles["evidence_verified"])
            self.assertGreater(particles["outside_view_placements_at_capture"], 0)
            self.assertTrue(any("outside" in cause and "viewport" in cause
                                for placement in particles["placements"]
                                for cause in placement["causes"]))
            self.assertEqual(result["lighting"]["policy_luminance"]["status"], "verified")
            # #225: record 0 by default, and its 0x17 colour is the floor.
            environment = result["lighting"]["environment"]
            self.assertEqual((environment["record"], environment["record_name"]), (0, "Sunrise_Clear"))
            floor = result["lighting"]["shadows"]["shadow_floor"]
            self.assertEqual(floor, environment["shadow_color"])
            for value, expected in zip(floor, (0.4, 0.4157, 0.6), strict=True):
                self.assertAlmostEqual(value, expected, places=3)
            # #291: blur 1 lets the soft filter and the depth bias apply; the
            # bias is small because Godot scales it by cascade depth and filter.
            shadows = result["lighting"]["shadows"]
            self.assertEqual(shadows["blur"], 1)
            self.assertAlmostEqual(shadows["bias"], 0.05, places=6)
            self.assertEqual(shadows["normal_bias"], 5)


    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
        "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_EAW_GAME_ROOT for the read-only corpus run")
    def test_naboo_environment_record_picks_the_battle_environment(self):
        # #225: retail draws one of Naboo's two environments per battle
        # (R-SEL-03). The option pins the one a retail capture drew; the
        # floor is that record's 0x17 colour per channel.
        land = pinned_reference("m1_reference", "land")
        game_root = pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"])
        with tempfile.TemporaryDirectory(prefix="eawr-map-environment-record-") as temporary:
            output = pathlib.Path(temporary)
            result = self._run(game_root, land["logical_path"], output / "noon.json",
                               ("--eawr-populate", "--eawr-map-effects", "off", "--eawr-lighting", "sh",
                                "--eawr-environment", "map", "--eawr-environment-record", "1",
                                "--eawr-shadows", "on", "--eawr-capture", str(output / "noon.png")))
            self.assertEqual(result["status"], "map_render_passed")
            environment = result["lighting"]["environment"]
            self.assertEqual((environment["record"], environment["record_name"]), (1, "Noon_Clear"))
            floor = result["lighting"]["shadows"]["shadow_floor"]
            self.assertEqual(floor, environment["shadow_color"])
            for value, expected in zip(floor, (0.651, 0.6431, 0.7255), strict=True):
                self.assertAlmostEqual(value, expected, places=3)
            beyond = self._run(game_root, land["logical_path"], output / "beyond.json",
                               ("--eawr-environment-record", "2"),
                               allowed_failure="--eawr-environment-record 2: the map declares 2 environment records")
            self.assertEqual(beyond["status"], "failed")


    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
        "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_EAW_GAME_ROOT for the FoC water run")
    def test_naboo_water_capture_clock_is_repeatable_and_moves(self):
        land = pinned_reference("m1_reference", "land")
        with tempfile.TemporaryDirectory(prefix="eawr-map-water-flow-") as temporary:
            output = pathlib.Path(temporary)
            captures = []
            for index, time in enumerate(("0.2", "0.2", "1.2")):
                capture = output / f"flow-{index}.png"
                result = self._run(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]),
                                   land["logical_path"], output / f"flow-{index}.json",
                                   ("--eawr-map-zoom", "0.32", "--eawr-map-target", "2750,3300",
                                    "--eawr-map-water-time", time, "--eawr-capture", str(capture)))
                self.assertEqual(result["water"]["rivers_drawn"], 4)
                self.assertFalse(result["water"]["plane_drawn"])
                captures.append(capture.read_bytes())
            self.assertEqual(captures[0], captures[1])
            self.assertNotEqual(captures[0], captures[2])


    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT")
        and Image, "set the graphical Godot variables and install Pillow")
    def test_naboo_river_takes_the_map_light(self):
        # TT-06/TT-07 (#11561): the river texture is grey-blue; the warm morning light turns it olive-brown. The original
        # shows red well above blue here, an unlit strip about equal amounts.
        land = pinned_reference("m1_reference", "land")
        with tempfile.TemporaryDirectory(prefix="eawr-map-river-light-") as temporary:
            capture = pathlib.Path(temporary) / "river.png"
            result = self._run(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]), land["logical_path"],
                               pathlib.Path(temporary) / "river.json",
                               ("--eawr-map-view", "tactical", "--eawr-map-target", "2823,3314",
                                "--eawr-environment", "map", "--eawr-environment-record", "0",
                                "--eawr-lighting", "sh", "--eawr-capture", str(capture)))
            self.assertEqual(result["water"]["rivers_drawn"], 4)
            image = Image.open(capture).convert("RGB")
            # The middle of the river at the target, in frame fractions.
            box = [round(value) for value in (0.505 * image.width, 0.47 * image.height, 0.527 * image.width, 0.51 * image.height)]
            red, green, blue = (sum(channel.tobytes()) / (channel.width * channel.height)
                                for channel in image.crop(box).split())
            self.assertGreater(red, blue + 25.0, (red, green, blue))
            self.assertGreater(green, blue + 15.0, (red, green, blue))


    @unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"),
                         "set EAWR_GODOT_VIEWER_RUNTIME_TEST to run the populated map mode")
    def test_synthetic_placements_populate_deterministically(self):
        expected = scene_fixture.EXPECTED
        hashes = []
        with tempfile.TemporaryDirectory(prefix="eawr-map-populate-") as temporary:
            root = scene_fixture.write_fixture_root(pathlib.Path(temporary))
            for attempt in range(2):
                report = pathlib.Path(temporary) / f"populated-{attempt}.json"
                result = self._run(root, scene_fixture.MAP_LOGICAL_PATH, report,
                                   ("--eawr-populate",))
                self.assertEqual(result["status"], "map_render_passed")
                self.assertTrue(result["evidence"]["verified"])
                populate = result["populate"]
                self.assertTrue(populate["requested"])
                for field in ("placements", "resolved", "drawable", "unresolved",
                              "scene_assets", "instances", "surfaces_uploaded"):
                    self.assertEqual(populate[field], expected[field], field)
                self.assertEqual(populate["drawn"], expected["drawable"])
                self.assertEqual(populate["surfaces_failed"], 0, populate["surface_failure"])
                for cause, count in populate["unresolved_by_cause"].items():
                    self.assertEqual(count, expected["by_cause"].get(cause, 0), cause)
                details = populate["unresolved_details"]
                self.assertEqual({cause: sum(group["count"] for group in groups)
                                  for cause, groups in details.items()},
                                 {cause: count for cause, count in expected["by_cause"].items() if count})
                self.assertEqual(details["shader_unsupported"], [
                    {"object_type": "EAWR_SCENE_BEACON",
                     "model_path": "data/art/models/eawr_scene_beacon.alo",
                     "shader": "MeshShadowVolume.fx", "count": 1},
                    {"object_type": "EAWR_SCENE_MARKER",
                     "model_path": "data/art/models/eawr_scene_marker.alo",
                     "shader": "MeshSolidColor.fx", "count": 1},
                ])
                self.assertEqual(populate["unsupported_surfaces_on_drawn_placements"],
                                 {"MeshShadowVolume.fx": 1})
                # The same surfaces, grouped by shader and route: a stencil shadow volume is a skip on purpose, not a gap.
                self.assertEqual(populate["dropped_layers"], {
                    "surfaces": 1, "unhandled_surfaces": 0,
                    "by_shader": [{"shader": "MeshShadowVolume.fx", "route": "intentional_skip", "surfaces": 1,
                                   "placements": 1, "object_type": "EAWR_SCENE_BEACON",
                                   "model_path": "data/art/models/eawr_scene_beacon.alo"}]})
                self._check_unit_evidence(populate)
                # Every drawn synthetic unit is large and unoccluded, so every
                # one must add coverage inside its own projected bounds.
                self.assertEqual(populate["evidence"]["units_with_coverage"], expected["drawable"])
                self.assertEqual(populate["evidence"]["changed_pixels_outside_unit_bounds"], 0)
                hashes.append(populate["scene_sha256"])
        self.assertRegex(hashes[0], r"^[0-9a-f]{64}$")
        self.assertEqual(hashes[0], hashes[1], "two consecutive runs must report the same scene hash")


    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
        "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_EAW_GAME_ROOT for the read-only corpus run")
    def test_pinned_land_reference_map_populates(self):
        land = pinned_reference(LAND_RUNTIME_ROLE, "land", LAND_RUNTIME_PATH)
        inventory = json.loads(UNRESOLVED.read_text(encoding="utf-8"))
        committed = next(entry for entry in inventory["maps"]
                         if entry["logical_path"] == land["logical_path"])
        with tempfile.TemporaryDirectory(prefix="eawr-map-populate-land-") as temporary:
            report = pathlib.Path(temporary) / "land-populated.json"
            result = self._run(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]),
                               land["logical_path"], report, ("--eawr-profile", "eaw", "--eawr-populate", "--eawr-map-view", "overview"))
            self.assertEqual(result["status"], "map_render_passed")
            self.assertEqual(result["map"]["sha256"], land["sha256"])
            populate = result["populate"]
            # R-ROT-01..03 (7eb40d84): regenerate the scanner pin with both formerly quarantined placements.
            self.assertEqual(populate["scene_sha256"], committed["scene_sha256"])
            self.assertEqual(populate["placements"], committed["placements"])
            self.assertEqual(populate["resolved"], committed["resolved"])
            self.assertEqual(populate["drawable"], committed["drawable"])
            self.assertEqual(populate["drawn"], committed["drawable"])
            self.assertEqual(populate["unresolved_by_cause"], {
                cause: committed["placements_by_cause"][cause]
                for cause in populate["unresolved_by_cause"]})
            self.assertEqual(populate["surfaces_failed"], 0, populate["surface_failure"])
            self._check_unit_evidence(populate)
            particles = result["map_particles"]
            self.assertTrue(particles["evidence_verified"])
            # The speeder's heat shimmer keys vertex alpha at 5/255, so its
            # distortion stays under the pixel-change threshold: drawn and
            # accounted, not verified.
            heat = [placement for placement in particles["placements"]
                    if placement["object_id"] == "p_sandspeederheat"]
            # R-ROT-01..03 (9e1ec35e): particles also restore the two tilted heat placements.
            self.assertEqual({placement["record_ordinal"] for placement in heat}, {47, 48, 49})
            self.assertEqual(len(heat), 3)
            for placement in heat:
                self.assertEqual(placement["status"], "drawn")
                self.assertIn("heat distortion cannot change a pixel above the threshold at its peak vertex alpha",
                              placement["causes"])
            self.assertEqual(particles["subpixel_heat_placements_at_capture"], 3)


    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT")
        and Image, "set the graphical Godot variables and install Pillow")
    def test_naboo_comms_array_turns_through_its_idle_clip(self):
        # #157: FoC Naboo's Team_00 communications array (RB_COMCENTER, a
        # 120 s clip at 30 fps) turns its dish between idle clock samples 10 s
        # apart, at a fixed tactical camera. Nothing else in the frame moves.
        land = pinned_reference("m1_reference", "land")
        root = pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"])
        with tempfile.TemporaryDirectory(prefix="eawr-map-land-idle-") as temporary:
            output = pathlib.Path(temporary)
            images = {}
            identities = []
            for offset in (0, 300):
                capture = output / f"idle-{offset}.png"
                result = self._run(root, land["logical_path"], output / f"idle-{offset}.json",
                                   ("--eawr-populate", "--eawr-map-zoom", "0.3", "--eawr-map-target", "529,3034",
                                    "--eawr-map-idle-offset", str(offset), "--eawr-capture", str(capture)))
                self.assertEqual(result["status"], "map_render_passed", result.get("failure"))
                self.assertEqual(result["map"]["sha256"], land["sha256"])
                animation = result["populate"]["unit_animation"]
                self.assertEqual((animation["clock"], animation["sample_at_capture"], animation["idle_offset"]),
                                 ("held", 59, offset))
                self.assertEqual(animation["idle_sample_failures"], 0)
                objects = {entry["object"]: entry for entry in animation["objects"]}
                array = objects["Team_00_Communications_Array"]
                self.assertEqual(array["clip"], "data/art/models/rb_comcenter_idle_00.ala")
                # A MultiplayerStructureMarker: no loop, no IDLE behaviour.
                self.assertEqual((array["loop"], array["restarts"], array["random_start"], array["rate_mod"]),
                                 (False, False, True, [1, 1]))
                # The mineral pads name IDLE in Behavior, so their clip restarts.
                self.assertTrue(objects["Skirmish_Mineral_Processor_Pad"]["restarts"])
                self.assertTrue(result["populate"]["evidence"]["verified"])
                identities.append(result["capture_identity"])
                # Unlit (no --eawr-lighting), so no bloom (#307) to spread the dish's change past its box.
                self.assertEqual(result["scene_bloom"]["status"], "lighting_off")
                images[offset] = Image.open(evidence_frame(capture, result)).convert("RGB")
            self.assertEqual(identities[0], identities[1])
            # e8eed89f (#515): the corrected 4:3 FOV enlarges the dish's projected sweep.
            dish = (320, 0, 930, 400)
            before, after = images[0], images[300]
            changed_inside = changed_outside = 0
            for y in range(before.height):
                for x in range(before.width):
                    if before.getpixel((x, y)) == after.getpixel((x, y)):
                        continue
                    if dish[0] <= x < dish[2] and dish[1] <= y < dish[3]:
                        changed_inside += 1
                    else:
                        changed_outside += 1
            self.assertGreater(changed_inside, 5000, "the dish turned between the two idle clock samples")
            self.assertEqual(changed_outside, 0, "only the idle clip moved")


    def test_land_idle_offset_requires_populate(self):
        executable = os.environ.get("EAWR_GODOT_EXECUTABLE")
        root = os.environ.get("EAWR_EAW_GAME_ROOT")
        if not (os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and executable and root):
            self.skipTest("set the graphical Godot variables and EAWR_EAW_GAME_ROOT")
        land = pinned_reference("m1_reference", "land")
        with tempfile.TemporaryDirectory(prefix="eawr-map-land-idle-refuse-") as temporary:
            report = pathlib.Path(temporary) / "refused.json"
            result = self._run(pathlib.Path(root), land["logical_path"], report,
                               ("--eawr-map-idle-offset", "30"),
                               allowed_failure="--eawr-map-idle-offset requires --eawr-populate")
            self.assertEqual(result["status"], "failed")


    @unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"),
                         "set EAWR_GODOT_VIEWER_RUNTIME_TEST to run the lit map mode")
    def test_synthetic_scene_is_lit_and_shadowed_under_both_policies(self):
        expected_coefficients = expected_default_sh_coefficients()
        means = {}
        with tempfile.TemporaryDirectory(prefix="eawr-map-lighting-") as temporary:
            root = scene_fixture.write_fixture_root(pathlib.Path(temporary))
            # Only a model with a shadow mesh casts: the boxes get one of their own shape.
            models = root / "GameData" / "Data" / "Art" / "Models"
            for name in ("eawr_scene_tower.alo", "eawr_scene_depot.alo"):
                box = scene_fixture.MODELS[name]
                (models / name).write_bytes(scene_fixture.alo_bytes(box + [("MeshShadowVolume.fx", "", *box[0][2:])]))
            for policy in ("sh", "hemisphere"):
                report = pathlib.Path(temporary) / f"lit-{policy}.json"
                result = self._run(root, scene_fixture.MAP_LOGICAL_PATH, report,
                                   ("--eawr-populate", "--eawr-lighting", policy, "--eawr-shadows", "on"))
                self.assertEqual(result["status"], "map_render_passed")
                lighting = result["lighting"]
                self._check_lighting_report(lighting, policy)
                self.assertEqual(lighting["environment"]["source"], "alo_viewer_default")
                for channel in range(3):
                    for index in range(9):
                        self.assertAlmostEqual(lighting["sh_light_all_coefficients"][channel][index],
                                               expected_coefficients[channel][index], places=4)
                self.assertEqual(lighting["shadows"]["models_without_shadow_mesh"], [])
                evidence = lighting["shadows"]["evidence"]
                # Box casters: the translated top face must darken, and the
                # rest of the flat terrain must not change.
                self.assertEqual(evidence["status"], "verified")
                self.assertEqual(evidence["criterion"], "translated_top_face_luminance")
                self.assertLessEqual(evidence["region_luminance_on"], 0.85 * evidence["region_luminance_off"])
                self.assertAlmostEqual(evidence["control_luminance_on"], evidence["control_luminance_off"],
                                       delta=0.01)
                self.assertEqual(lighting["shadows"]["shadow_receiving_legacy_materials"], 3)
                luminance = lighting["policy_luminance"]
                self.assertEqual(luminance["status"], "verified")
                for name in ("sh", "hemisphere"):
                    self.assertGreater(luminance[name]["mean"], 0.02)
                    self.assertLess(luminance[name]["mean"], 0.98)
                    self.assertLess(luminance[name]["saturated_fraction"], 0.5)
                means[policy] = (luminance["sh"]["mean"], luminance["hemisphere"]["mean"])
                # Units still draw and are attributable under lighting.
                self.assertTrue(result["populate"]["evidence"]["verified"])
        # The same two policy captures come out of either configured policy.
        self.assertAlmostEqual(means["sh"][0], means["hemisphere"][0], places=3)
        self.assertAlmostEqual(means["sh"][1], means["hemisphere"][1], places=3)
        self.assertGreater(abs(means["sh"][0] - means["sh"][1]), 0.01)


    @unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"),
                         "set EAWR_GODOT_VIEWER_RUNTIME_TEST to run the lit map mode")
    def test_a_model_without_a_shadow_mesh_casts_none(self):
        """The fixture's towers and depot carry no shadow mesh, its beacon does: only the beacon darkens the ground."""
        with tempfile.TemporaryDirectory(prefix="eawr-map-casters-") as temporary:
            root = scene_fixture.write_fixture_root(pathlib.Path(temporary))
            report = pathlib.Path(temporary) / "casters.json"
            result = self._run(root, scene_fixture.MAP_LOGICAL_PATH, report,
                               ("--eawr-populate", "--eawr-lighting", "sh", "--eawr-shadows", "on"))
        shadows = result["lighting"]["shadows"]
        self.assertEqual(sorted(path.rsplit("/", 1)[-1] for path in shadows["models_without_shadow_mesh"]),
                         ["eawr_scene_depot.alo", "eawr_scene_tower.alo"])
        evidence = shadows["evidence"]
        self.assertEqual(evidence["regions"], 1, "only the beacon is a caster")
        # Outside the beacon's own shadow nothing darkens: a tower that still cast would show here.
        self.assertAlmostEqual(evidence["control_luminance_on"], evidence["control_luminance_off"], delta=0.0005)
        self.assertIn(evidence["status"], ("verified", "not_measurable"))


    @unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"),
                         "set EAWR_GODOT_VIEWER_RUNTIME_TEST to run the lit map mode")
    def test_shadows_need_a_lighting_policy(self):
        executable = os.environ.get("EAWR_GODOT_EXECUTABLE")
        with tempfile.TemporaryDirectory(prefix="eawr-map-lighting-off-") as temporary:
            root = scene_fixture.write_fixture_root(pathlib.Path(temporary))
            report = pathlib.Path(temporary) / "refused.json"
            completed = subprocess.run(
                [executable, "--path", str(ROOT / "apps/viewer/project"), "--",
                 "--eawr-map", scene_fixture.MAP_LOGICAL_PATH, "--eawr-game-root", str(root),
                 "--eawr-report", str(report), "--eawr-shadows", "on"],
                cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False)
            self.assertNotEqual(completed.returncode, 0)
            result = json.loads(report.read_text(encoding="utf-8"))
            self.assertEqual(result["status"], "failed")
            self.assertIn("lighting policy", result["failure"])


    @unittest.skipUnless(
        os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
        "set EAWR_GODOT_VIEWER_RUNTIME_TEST and EAWR_EAW_GAME_ROOT for the read-only corpus run")
    def test_pinned_land_reference_map_is_lit_and_shadowed(self):
        land = pinned_reference(LAND_RUNTIME_ROLE, "land", LAND_RUNTIME_PATH)
        inventory = json.loads(UNRESOLVED.read_text(encoding="utf-8"))
        committed = next(entry for entry in inventory["maps"]
                         if entry["logical_path"] == land["logical_path"])
        with tempfile.TemporaryDirectory(prefix="eawr-map-lighting-land-") as temporary:
            report = pathlib.Path(temporary) / "land-lit.json"
            result = self._run(pathlib.Path(os.environ["EAWR_EAW_GAME_ROOT"]), land["logical_path"], report,
                               ("--eawr-profile", "eaw", "--eawr-populate", "--eawr-lighting", "sh", "--eawr-shadows", "on",
                                "--eawr-map-view", "overview"))
            self.assertEqual(result["status"], "map_render_passed")
            self.assertEqual(result["map"]["sha256"], land["sha256"])
            # R-ROT-01..03 (7eb40d84): the lit run uses the same regenerated full-transform scene pin.
            self.assertEqual(result["populate"]["scene_sha256"], committed["scene_sha256"])
            lighting = result["lighting"]
            self._check_lighting_report(lighting, "sh")
            self.assertEqual(lighting["shadows"]["skydome_casts_shadows"], False)
            self.assertIn(lighting["shadows"]["evidence"]["status"], {"verified", "inconclusive"})
            self.assertEqual(lighting["policy_luminance"]["status"], "verified")
