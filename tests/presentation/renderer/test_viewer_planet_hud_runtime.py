"""GC names use authoritative locations and draw through the HUD canvas."""
import json
import math
import os
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires GPU viewer and installed FoC")
class PlanetHudRuntime(unittest.TestCase):
    def test_authored_gc_menu_controls_are_present(self):
        data, _ = self.capture("Sandbox_Equal_Footing_Rebel")
        controls = {row["name"]: row for row in data["command_bar"]["controls"]}
        for name in ("b_story_arc_g", "b_option_g", "b_camera_g"):
            with self.subTest(control=name):
                self.assertIn(name, controls)
                self.assertTrue(controls[name]["visible"])
        self.assertTrue(controls["b_story_arc_g"]["enabled"])
        self.assertTrue(controls["b_option_g"]["enabled"])
        self.assertTrue(controls["b_camera_g"]["enabled"])  # #6291: the camera button starts the galactic tour

    def test_localized_date_and_technology_readouts_keep_their_case(self):
        data, _ = self.capture("Sandbox_Equal_Footing_Rebel")
        labels = {row["name"]: row for row in data["command_bar"]["planet_block"]}
        self.assertEqual(labels["Text_Day_Counter"]["text"], "Day: 1")
        self.assertEqual(labels["Text_Tech_Level"]["text"], "Tech: 2")
        self.assertTrue(labels["Text_Tech_Level"]["visible"])

    def capture(self, campaign, *extra, engine_args=()):
        # Imported BASE/HEAD capture helpers keep their original verification policy.
        verify = isinstance(self, PlanetHudRuntime)
        verify_args = ("--eawr-galactic-hud-verify", "yes") if verify else ()
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-planet-hud-"))
        report, capture = directory / "report.json", directory / "capture.png"
        result = subprocess.run([
            os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720", *engine_args,
            "--path", str(ROOT / "apps/viewer/project"), "--", "--eawr-galactic", campaign,
            *verify_args, "--eawr-game-root", GAME_ROOT, "--eawr-galactic-paused", "yes",
            "--eawr-report", str(report), "--eawr-capture", str(capture), *extra],
            cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        if verify:
            self.assertGreater(data["hud_work"]["verify_checks"], 0)
            self.assertEqual(data["hud_work"]["verify_mismatches"], 0, data["hud_work"].get("verify_detail"))
        self.assertEqual(result.returncode, 0, data.get("failure") or result.stdout + result.stderr)
        self.assertEqual(data["status"], "captured")
        return data, capture

    def check_label_pixels(self, data, capture, expected_minimum=3):
        from tests.presentation.renderer.space_map_test_support import decode_png
        width, height, rows = decode_png(capture.read_bytes())
        tested = 0
        for label in data["hud"]["labels"]:
            x, y, w, h = label["rect"]
            if not label["visible"] or x < 0 or y < 0 or x + w >= width or y + h >= height:
                continue
            # The opaque Game Paused banner and Resume button cover the top rows: a name under them shows no glyph.
            if y + h < 72:
                continue
            rgb = label["colour"]
            pixels = [pixel for row in rows[int(y):int(y + h + 1)]
                      for pixel in row[int(x):int(x + w + 1)]]
            matching = sum(all(abs(pixel[channel] - rgb[channel]) <= 16 for channel in range(3))
                           for pixel in pixels)
            self.assertGreaterEqual(matching, 6, f"name has no coloured glyph pixels: {label}")
            tested += 1
        self.assertGreaterEqual(tested, expected_minimum)

    def test_campaign_names_exclude_art_and_clear_unpublished_facts(self):
        data, capture = self.capture("Sandbox_Equal_Footing_Underworld")
        hud = data["hud"]
        self.assertEqual(hud["planet_source"], "GalacticSnapshot")
        self.assertEqual(hud["production_source"], "unavailable")
        self.assertTrue(hud["selected_income"].startswith("$ "))
        planets = {planet["id"] for planet in data["planets"] if planet["layer"] == "world"}
        self.assertEqual(hud["observer_facts"], len(planets))
        facts = {row["planet"]: row for row in hud["intelligence"]}
        self.assertEqual(set(facts), planets)
        self.assertEqual(data["map_input"]["discovery_source"], "published-local-faction-observer")
        discovered = {planet for planet, fact in facts.items() if fact["discovered"]}
        # WGUI-01/04/107: installed starting owners expand discovery even paused.
        # Retail Equal Footing day-1 captures (GC-DISC-01; out/gc-4164/retail.md) show
        # full nearby planets and grid shells together, with known owner colours.
        self.assertIn(hud["selected"], discovered)
        self.assertGreater(len(discovered), 1)
        self.assertLess(len(discovered), len(planets), "discovery must retain the unscouted systems")
        self.assertNotEqual(hud["selected"], 0)
        # WGUI-38: every named planet keeps its name; undiscovered ones in the neutral colour.
        named_world = {planet["id"] for planet in data["planets"] if planet["layer"] == "world"}
        self.assertEqual({label["planet"] for label in hud["labels"]}, named_world)
        self.assertEqual({label["planet"] for label in hud["labels"] if label["visible"]}, named_world)
        for planet, fact in facts.items():
            if planet not in discovered:
                self.assertEqual(fact["name"], "")
                for field in ["owner", "income", "ground", "space", "structures", "control"]:
                    self.assertIsNone(fact[field], (planet, field))
        hidden = [planet for planet in data["planets"] if not planet["show_name"]]
        self.assertEqual(len(hidden), 1, "stock campaign must contain the unnamed galaxy core")
        self.assertEqual(hidden[0]["name"].upper(), "GALAXY_CORE_ART_MODEL")
        named = {planet["id"] for planet in data["planets"] if planet["show_name"]}
        self.assertTrue(discovered)
        self.assertTrue(discovered <= named, "admitted normal planets must retain their names")
        self.assertNotIn(hidden[0]["id"], {label["planet"] for label in hud["labels"]},
                         "unnamed art must have neither a label nor its native hover control")
        colours = {planet["id"]: planet["colour"] for planet in data["planets"]}
        for label in hud["labels"]:
            self.assertEqual(label["text"], label["text"].upper())
            self.assertNotIn("GALAXY_CORE_ART", label["text"])
            fact = facts[label["planet"]]
            expected = colours[label["planet"]] if fact["discovered"] and fact["owner"] is not None else [100, 100, 100]
            self.assertEqual(label["colour"], expected, "name tint requires discovery and published ownership")
        self.check_label_pixels(data, capture, expected_minimum=1)

        # GC-DISC-01 (out/gc-4164/retail.md) is a Rebel capture. Keep the
        # original Underworld case above, and pin the matching retail setup:
        # Bespin/Mustafar are textured and red; Corulag remains a grey shell.
        retail, _ = self.capture("Sandbox_Equal_Footing_Rebel")
        retail_planets = {planet["name"]: planet for planet in retail["planets"]}
        retail_facts = {row["planet"]: row for row in retail["hud"]["intelligence"]}
        retail_labels = {row["planet"]: row for row in retail["hud"]["labels"]}
        for name, known in (("Bespin", True), ("Mustafar", True), ("Corulag", False)):
            with self.subTest(retail_planet=name):
                planet = retail_planets[name]
                identity = planet["id"]
                self.assertEqual(retail_facts[identity]["discovered"], known)
                self.assertEqual(planet["drawn"], "model")
                self.assertIn(identity, retail["shell_models"])
                self.assertEqual(identity in retail["alternate2_planets"], not known)
                self.assertEqual(identity in retail["shell_drawn_planets"], not known)
                self.assertEqual(retail_labels[identity]["colour"], planet["colour"] if known else [100, 100, 100])
                if known:
                    self.assertEqual(planet["faction"], "Rebel")
                    self.assertEqual(retail_facts[identity]["owner"], planet["owner"])

    def test_overview_names_ignore_object_show_name(self):
        import xml.etree.ElementTree as ET
        from tools.inventory.census_catalog import Catalog

        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-name-override-"))
        xml = directory / "Data" / "XML"
        xml.mkdir(parents=True)
        (xml.parent / "MegaFiles.xml").write_text("<Mega_Files><File>Absent.meg</File></Mega_Files>", encoding="utf-8")
        planets, _ = Catalog(GAME_ROOT).read("data/xml/planets.xml")
        for name, value in (("coruscant", None), ("kuat", "No")):
            planet = next(row for row in planets if row.get("Name", "").lower() == name)
            flag = planet.find("Show_Name")
            self.assertIsNotNone(flag)
            if value is None:
                planet.remove(flag)
            else:
                flag.text = value
        (xml / "Planets.xml").write_text(ET.tostring(planets, encoding="unicode"), encoding="utf-8")
        data, _ = self.capture("Sandbox_Equal_Footing_Empire", "--eawr-mod-root", str(directory))
        worlds = {row["name"].lower(): row for row in data["planets"]}
        labels = {row["planet"]: row for row in data["hud"]["labels"]}
        for name in ("coruscant", "kuat"):
            self.assertFalse(worlds[name]["show_name"])
            self.assertIn(worlds[name]["id"], labels)
            self.assertTrue(labels[worlds[name]["id"]]["visible"])


    def test_name_glyphs_have_the_originals_solid_one_pixel_outline(self):
        # GHUD-S66 / WGUI-96: the text builder puts the largest coverage of the eight neighbouring texels around every
        # glyph pixel, so a name over a bright backdrop is ringed in solid black, not a soft, partly covered edge.
        from tests.presentation.renderer.space_map_test_support import decode_png
        data, capture = self.capture("Sandbox_Equal_Footing_Empire")
        width, height, rows = decode_png(capture.read_bytes())
        luma = lambda pixel: 0.299 * pixel[0] + 0.587 * pixel[1] + 0.114 * pixel[2]
        checked = 0
        ratios = []
        for label in data["hud"]["labels"]:
            x, y, w, h = map(int, label["rect"])
            x0, y0, x1, y1 = x - 3, y - 3, x + w + 4, y + h + 4
            if not label["visible"] or x0 < 0 or y0 < 0 or x1 >= width or y1 >= height:
                continue
            rgb = label["colour"]
            ink = {(px, py) for py in range(y0, y1) for px in range(x0, x1)
                   if all(abs(rows[py][px][channel] - rgb[channel]) <= 16 for channel in range(3))}
            if len(ink) < 20:
                continue
            near = {(px + dx, py + dy) for px, py in ink for dx in (-1, 0, 1) for dy in (-1, 0, 1)} - ink
            ring = [rows[py][px] for px, py in near if x0 <= px < x1 and y0 <= py < y1]
            far = [rows[py][px] for py in range(y0, y1) for px in range(x0, x1)
                   if (px, py) not in ink and (px, py) not in near]
            ink_luma = luma(rgb)
            # Over a dark backdrop a missing outline cannot be told apart: only brighter surroundings count.
            if not far or sum(map(luma, far)) / len(far) < 0.3 * ink_luma:
                continue
            # The same measure on the main-branch build is 0.00 here (a soft edge at 0.3 to 0.6 of the ink), on the
            # retail frames 0.7 to 0.8 (glyph edges that are only partly covered keep some of the ring grey). A name under
            # an opaque HUD panel shows no ring, so the middle name decides, not each one.
            ratios.append(sum(luma(pixel) <= 0.25 * ink_luma for pixel in ring) / len(ring))
            checked += 1
        ratios.sort()
        self.assertGreaterEqual(checked, 1, "no name over a bright backdrop to check")
        self.assertGreaterEqual(ratios[len(ratios) // 2], 0.45, f"the outline is not solid black: {ratios}")

    def test_name_sits_right_of_the_planet_on_its_centre_row(self):
        # GHUDL-15 / WGUI-96: the name is left justified at one authored X
        # offset from the projected planet point and centred on that row.
        data, _ = self.capture("Sandbox_Equal_Footing_Underworld")
        anchored = [label for label in data["hud"]["labels"] if label["visible"] and "anchor" in label]
        self.assertTrue(anchored)
        offsets = set()
        for label in anchored:
            x, y, _, h = label["rect"]
            anchor_x, anchor_y = label["anchor"]
            self.assertGreater(x, anchor_x, label)
            self.assertLessEqual(abs(y + h / 2 - anchor_y), 1.0, f"name is off the planet's centre row: {label}")
            offsets.add(round(x - anchor_x, 2))
        self.assertEqual(len(offsets), 1, f"names must share one authored offset: {offsets}")

    def test_status_icons_sit_under_the_name(self):
        data, _ = self.capture("Sandbox_Equal_Footing_Underworld")
        labels = {label["planet"]: label for label in data["hud"]["labels"]}
        for icon in data["hud"]["status_icons"]:
            if not icon["visible"] or icon["planet"] not in labels or "anchor" not in icon:
                continue
            x, y, w, h = icon["rect"]
            name = labels[icon["planet"]]
            self.assertLessEqual(abs(x - name["rect"][0]), 1.0, f"icon row starts at the name's left edge: {icon}")
            self.assertGreater(y + h / 2, icon["anchor"][1], f"status icons sit below the planet row: {icon}")
        # Debug build: a planet owned by a corruption-benefiting faction is
        # corrupted, so the information icon never marks the local home.
        facts = {row["planet"]: row for row in data["hud"]["intelligence"]}
        home = data["hud"]["selected"]
        self.assertNotEqual(home, 0)
        self.assertIsNotNone(facts[home]["owner"])
        self.assertFalse(any(icon["planet"] == home and icon["kind"] == "corruption_info" and icon["visible"]
                             for icon in data["hud"]["status_icons"]))
        self.assertTrue(any(icon["kind"] == "corruption_info" and icon["visible"]
                            for icon in data["hud"]["status_icons"]), "foreign planets keep the information icon")

    def test_home_planet_shows_its_faction_hero_icon(self):
        # #4375 / WGSI-1..3: the Empire's named heroes stand on Coruscant at the start, so its status row leads with the
        # Empire hero icon (kind effect_9 = the evil side's hero icon); the red/green look icons (effect_6/7) are absent.
        data, _ = self.capture("Sandbox_Equal_Footing_Empire")
        home = data["hud"]["selected"]
        self.assertNotEqual(home, 0)
        icons = [icon for icon in data["hud"]["status_icons"] if icon["planet"] == home and icon["visible"]]
        hero = [icon for icon in icons if icon["kind"] == "effect_9"]
        self.assertEqual(len(hero), 1, f"the home planet shows the Empire hero icon once: {icons}")
        for other in icons:
            if other is not hero[0]:
                self.assertLessEqual(hero[0]["rect"][0], other["rect"][0], f"hero icons lead the row: {icons}")
        self.assertFalse(any(icon["visible"] and icon["kind"] in ("effect_6", "effect_7")
                             for icon in data["hud"]["status_icons"]))

    def test_name_draws_over_the_status_icons_of_its_planet(self):
        # The original draws a planet's name over its hero medal (the medal sits under the last letters of a centred name).
        # Overlays draw in sibling order, so the name label must come after every effect icon of the same planet.
        data, _ = self.capture("Sandbox_Equal_Footing_Empire")
        labels = {label["planet"]: label for label in data["hud"]["labels"]}
        checked = 0
        for icon in data["hud"]["status_icons"]:
            if "sibling_index" not in icon or icon["planet"] not in labels or not icon["visible"]:
                continue
            checked += 1
            self.assertGreater(labels[icon["planet"]]["sibling_index"], icon["sibling_index"],
                               f"the name is drawn over the status icon: {icon}")
        self.assertGreater(checked, 0, "at least the home planet's hero icon is checked")

    def test_weather_icons_follow_the_third_map_filter(self):
        # #2987 / WGFI-1: every planet's weather icon shows only while the third filter bit is on, below-left of the
        # planet's point (g_weather offset -20 -31); the retail start has every filter off.
        off, _ = self.capture("Sandbox_Equal_Footing_Empire")
        self.assertFalse(any(icon["kind"] == "weather" and icon["visible"] for icon in off["hud"]["status_icons"]))
        data, _ = self.capture("Sandbox_Equal_Footing_Empire", "--eawr-galactic-filters", "4")
        weather = [icon for icon in data["hud"]["status_icons"] if icon["kind"] == "weather" and icon["visible"]]
        self.assertGreater(len(weather), 3, "stock planets carry weather icons")
        for icon in weather:
            if "anchor" not in icon:
                continue
            x, y, w, h = icon["rect"]
            self.assertLess(x + w / 2, icon["anchor"][0], f"the weather icon sits left of the planet point: {icon}")
            self.assertGreater(y + h / 2, icon["anchor"][1], f"the weather icon sits below the planet point: {icon}")

    def test_synthetic_observer_fixture_uses_faction_colours(self):
        data, capture = self.capture("synthetic")
        planets = {planet["id"]: planet for planet in data["planets"]}
        for label in data["hud"]["labels"]:
            self.assertEqual(label["colour"], planets[label["planet"]]["colour"])
        self.check_label_pixels(data, capture)

    def test_only_transit_fleets_have_world_models(self):
        data, _ = self.capture("synthetic", "--eawr-galactic-hud-fixture", "fleet-transit")
        moving = [row for row in data["fleets"] if row["transit"]]
        stationed = [row for row in data["fleets"] if not row["transit"]]
        self.assertEqual(len(moving), 1)
        self.assertTrue(stationed)
        self.assertEqual(moving[0]["fleet"], 601)
        self.assertEqual(moving[0]["destination"], 102)
        self.assertEqual(len(moving[0]["facing"]), 3)
        source = next(row for row in data["planets"] if row["id"] == 101)
        self.assertNotEqual(moving[0]["position"], source["position"])
        # #3071: the model turns to the facing, which points along the hop.
        target = next(row for row in data["planets"] if row["id"] == 102)["position"]
        dx, dy = target[0] - moving[0]["position"][0], target[1] - moving[0]["position"][1]
        fx, fy = moving[0]["facing"][0], moving[0]["facing"][1]
        self.assertGreater((fx * dx + fy * dy) / (math.hypot(fx, fy) * math.hypot(dx, dy)), 0.99)
        self.assertGreater(moving[0]["world_model_instances"], 0)
        self.assertTrue(all(row["world_model_instances"] == 0 for row in stationed))
        self.assertTrue(any(row["visible"] for row in data["fleet_hud"]["presence"]))

    def test_command_bar_opaque_pixels_occlude_late_planet_overlay(self):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-planet-occlusion-"))
        driver = directory / "driver.gd"
        driver.write_text('''extends SceneTree
var frame = 0
var label
var shell
var output = %s
func _initialize():
    root.borderless = true
    root.position = Vector2i.ZERO
    root.size = Vector2i(1280, 720)
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func _process(_delta):
    frame += 1
    if frame == 120:
        current_scene.set_process(false)
        label = root.find_child("planet_name_101", true, false)
        assert(label != null)
        shell = root.find_child("Text_Credits", true, false).get_parent().get_parent()
        label.text = "MMMMMMMMMMMM"
        label.add_theme_color_override("font_color", Color(1, 0, 1))
        label.position = Vector2(350, 680)
        label.show()
    if frame == 125:
        root.get_texture().get_image().save_png(output + "/overlay.png")
        label.hide()
    if frame == 130:
        root.get_texture().get_image().save_png(output + "/hidden.png")
        label.show()
        shell.hide()
    if frame == 135:
        root.get_texture().get_image().save_png(output + "/exposed.png")
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''' % json.dumps(directory.as_posix()), encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "synthetic", "--eawr-galactic-hud-fixture", "production",
            "--eawr-galactic-hud-verify", "yes", "--eawr-game-root", GAME_ROOT, "--eawr-galactic-paused", "yes",
            "--eawr-report", str(directory / "report.json")],
            cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        work = json.loads((directory / "report.json").read_text(encoding="utf-8"))["hud_work"]
        self.assertGreater(work["verify_checks"], 0)
        self.assertEqual(work["verify_mismatches"], 0, work.get("verify_detail"))
        from tests.presentation.renderer.space_map_test_support import decode_png
        images = {name: decode_png((directory / (name + ".png")).read_bytes())[2]
                  for name in ["overlay", "hidden", "exposed"]}
        # Keep the map/animation outside this opaque production-shell interior
        # out of the comparison; the exposed control proves the glyphs exist.
        crop = lambda rows: [pixel for row in rows[680:696] for pixel in row[350:445]]
        self.assertEqual(crop(images["overlay"]), crop(images["hidden"]))
        self.assertGreater(sum(pixel[0] > 180 and pixel[1] < 80 and pixel[2] > 180
                               for pixel in crop(images["exposed"])), 20)

    def test_focused_view_hides_overview_labels(self):
        overview, _ = self.capture("Sandbox_Equal_Footing_Underworld")
        home = overview["hud"]["selected"]
        self.assertNotEqual(home, 0)
        self.assertTrue(any(label["planet"] == home and label["visible"]
                            for label in overview["hud"]["labels"]))
        # The neutral layout discovers only its authored home. Focus that
        # published planet so this tests fading an admitted overview label.
        data, _ = self.capture("Sandbox_Equal_Footing_Underworld",
                               "--eawr-galactic-focus", str(home), "--eawr-galactic-flight-ms", "750")
        self.assertEqual(data["flights"][0]["state"], "focused")
        self.assertGreater(len(data["hud"]["labels"]), 0)
        self.assertTrue(all(not label["visible"] and label["alpha"] == 0 for label in data["hud"]["labels"]))
        if data["hud"]["selected"]:
            self.assertTrue(data["hud"]["selected_income"].startswith("$ "))
        else:
            self.assertEqual(data["hud"]["selected_income"], "")

    def test_gc_shell_omissions_are_logged_once(self):
        data, capture = self.capture("Sandbox_Equal_Footing_Rebel")
        self.assertGreater(data["command_bar"]["meshes"], 0)
        log = (capture.parent / "viewer.log").read_text(encoding="utf-8")
        summary = [line for line in log.splitlines() if "optional binding diagnostics;" in line]
        self.assertEqual(len(summary), 1)
        self.assertIn("tactical-only controls may remain absent", summary[0])
        self.assertIn("is not in the shell", summary[0])
        self.assertIn("GC shell (", summary[0])

if __name__ == "__main__":
    unittest.main()
