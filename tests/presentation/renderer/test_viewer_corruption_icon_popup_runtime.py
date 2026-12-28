"""WGCI-1..3: the hover popups of a planet's corruption icons (lit captures)."""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

from tests.presentation.renderer import test_viewer_galactic_mod_texts_runtime as mods
from tests.presentation.renderer import test_viewer_planet_hud_runtime as support

DRIVER = '''extends SceneTree
var elapsed = 0.0
var hovered = false
func _initialize():
    var instance = load("res://main.tscn").instantiate()
    root.add_child(instance)
    current_scene = instance
func per_type_icon():
    # The per-type icon has no plain tooltip; the information icon carries one.
    for node in root.find_children("planet_corruption_icon_*", "TextureRect", true, false):
        if not node.is_visible_in_tree() or node.tooltip_text != "":
            continue
        var rect = node.get_global_rect()
        if rect.position.x > 20 and rect.end.x < 1260 and rect.position.y > 40 and rect.end.y < 560:
            return node
    return null
func _process(delta):
    elapsed += delta
    if not hovered and elapsed > 3.0:
        var icon = per_type_icon()
        if icon != null:
            var motion = InputEventMouseMotion.new()
            motion.position = icon.get_global_rect().get_center()
            motion.global_position = motion.position
            Input.parse_input_event(motion)
            hovered = true
    if elapsed > 9.0:
        root.get_texture().get_image().save_png(%s)
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
'''


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class CorruptionIconPopupRuntime(unittest.TestCase):
    def run_viewer(self, name, *extra):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-corruption-icon-"))
        report, capture, driver = [directory / file for file in ("report.json", name + ".png", "driver.gd")]
        driver.write_text(DRIVER % json.dumps(capture.as_posix()), encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "synthetic", "--eawr-galactic-hud-fixture", "corruption-icons",
            "--eawr-game-root", support.GAME_ROOT,
            "--eawr-galactic-paused", "yes", "--eawr-lighting", "sh", "--eawr-environment", "map",
            "--eawr-shadows", "on", "--eawr-report", str(report), *extra], cwd=support.ROOT,
            capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        self.assertTrue(capture.is_file())
        return json.loads(report.read_text(encoding="utf-8")), capture

    def test_per_type_icon_popup_names_the_type_and_its_mission(self):
        data, capture = self.run_viewer("per_type_popup", "--eawr-galactic-filters", "4")
        popup = data["encyclopedia"]
        self.assertTrue(popup["visible"], popup)
        self.assertTrue(popup["planet_corruption"] and popup["planet_ability"], popup)
        self.assertGreater(popup["alpha"], 0)
        self.assertTrue(popup["title"], "the popup names the corruption type")
        self.assertTrue(popup["body"], "the popup carries the mission blurb")
        self.assertRegex(popup["icon"], r"^i_button_corruption_\w+_b\.tga$")
        self.assertIsNone(popup["price"])
        # Bribery, Piracy or Corrupt Militia: the fixture publishes those three types.
        self.assertTrue(any(word in popup["title"] for word in ("Bribery", "Piracy", "Militia")), popup["title"])
        self.assertTrue(capture.is_file())

    def test_no_popup_while_the_corruption_filter_is_off(self):
        data, _ = self.run_viewer("filter_off")
        # The information icon stays (it is not gated by the filter) but it has no popup; no per-type icon is drawn to hover.
        self.assertFalse(data["encyclopedia"]["planet_corruption"], data["encyclopedia"])
        self.assertFalse(data["encyclopedia"]["visible"], data["encyclopedia"])


HOVER_DRIVER = '''extends SceneTree
var elapsed = 0.0
var hovered = false
var hovered_at = 0.0
var panning = false
var still_at = 0.0
var last_position = Vector2.ZERO
func _initialize():
    var instance = load("res://main.tscn").instantiate()
    root.add_child(instance)
    current_scene = instance
func press_left(down):
    var key = InputEventKey.new()
    key.keycode = KEY_LEFT
    key.physical_keycode = KEY_LEFT
    key.pressed = down
    Input.parse_input_event(key)
func _process(delta):
    elapsed += delta
    if not hovered and elapsed > 3.0:
        var icon = root.find_child("planet_corruption_icon_101", true, false)
        var rect = icon.get_global_rect() if icon != null else Rect2()
        # The fixture planet sits off the left edge: pan the map with the arrow key until its icon is inside the
        # viewport, then hover it once the map stands still: an icon that slides on after the hover loses the pointer.
        if icon != null and icon.is_visible_in_tree() and rect.position.x > 60 and rect.end.x < 1200 and rect.position.y > 60 and rect.end.y < 520:
            if panning:
                press_left(false)
                panning = false
            if rect.position != last_position:
                last_position = rect.position
                still_at = elapsed
            elif elapsed - still_at > 0.5:
                var motion = InputEventMouseMotion.new()
                motion.position = rect.get_center()
                motion.global_position = motion.position
                Input.parse_input_event(motion)
                hovered = true
                hovered_at = elapsed
        elif not panning:
            press_left(true)
            panning = true
    if elapsed > 25.0 or (hovered and elapsed - hovered_at > 6.0):
        var card = root.find_child("CorruptionInformationCard", true, false)
        var under_pointer = root.gui_get_hovered_control()
        var on_icon = under_pointer != null and under_pointer.name == "planet_corruption_icon_101"
        var data = {"hovered": hovered and on_icon, "visible": card != null and card.is_visible_in_tree(), "labels": [], "images": []}
        if card != null:
            var rect = card.get_global_rect()
            data["rect"] = [rect.position.x, rect.position.y, rect.size.x, rect.size.y]
            for node in card.find_children("*", "Label", true, false):
                var ink = node.get_theme_color("font_color")
                data["labels"].append({"name": str(node.name), "text": node.text, "ink": [ink.r, ink.g, ink.b]})
            for node in card.find_children("*", "TextureRect", true, false):
                var at = node.get_global_rect().get_center()
                data["images"].append({"name": str(node.name), "art": node.get_meta("art", ""), "at": [at.x, at.y], "tint": [node.modulate.r, node.modulate.g, node.modulate.b]})
        FileAccess.open(%s, FileAccess.WRITE).store_string(JSON.stringify(data))
        root.get_texture().get_image().save_png(%s)
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
'''


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class CorruptionInformationHoverRuntime(unittest.TestCase):
    def capture(self, fixture):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-corruption-hover-"))
        report, card, capture, driver = [directory / file for file in
            ("report.json", "card.json", "capture.png", "driver.gd")]
        driver.write_text(HOVER_DRIVER % (json.dumps(card.as_posix()), json.dumps(capture.as_posix())), encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "synthetic", "--eawr-galactic-hud-fixture", fixture,
            "--eawr-game-root", support.GAME_ROOT, "--eawr-galactic-paused", "yes",
            "--eawr-lighting", "sh", "--eawr-environment", "map", "--eawr-shadows", "on",
            "--eawr-report", str(report)], cwd=support.ROOT, capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("ERROR:", result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertFalse(data["corruption_hud"]["active"], "hover must not open the modal dialog")
        self.assertEqual(data["corruption_hud"]["choices_accepted"], 0)
        self.assertTrue(capture.is_file())
        return json.loads(card.read_text(encoding="utf-8"))

    def test_information_card_lists_choices_costs_and_requirement_markers(self):
        card = self.capture("corruption-hover")
        self.assertTrue(card["hovered"] and card["visible"], card)
        labels = {row["name"]: row["text"] for row in card["labels"]}
        self.assertTrue(labels["title"], card)
        for slot, cost in ((1, "250"), (2, "2000"), (3, "400")):
            self.assertIn(cost, labels[f"cost_{slot}"].replace(",", ""), card)
        images = {row["name"]: row["art"] for row in card["images"]}
        self.assertIn("piracy", images["choice_1_icon"])
        self.assertIn("bribery", images["choice_2_icon"])
        self.assertIn("black_market", images["choice_3_icon"])
        self.assertEqual(labels["units_1"], "1/1")
        self.assertEqual(labels["units_3"], "0/2")
        self.assertEqual(labels["mission_2"], "1/1")
        self.assertEqual(labels["mission_3"], "1/2")
        self.assertEqual(images["marker_2_icon"], "i_encyclopedia_arrow.tga", "price does not affect prerequisite completion")
        self.assertEqual(images["marker_3_icon"], "i_encyclopedia_arrow_red.tga")
        ink = {row["name"]: row["ink"] for row in card["labels"]}
        self.assertEqual(ink["cost_2"], [1, 0, 0])
        self.assertEqual(ink["cost_1"], [1, 1, 1])
        geometry = {row["name"]: row for row in card["images"]}
        self.assertLess(geometry["choice_3_icon"]["tint"][0], 1)
        self.assertEqual(geometry["choice_2_icon"]["tint"], [1, 1, 1])
        gaps = [geometry[f"mission_{slot}_icon"]["at"][0] - geometry[f"cost_{slot}_icon"]["at"][0] for slot in (2, 3)]
        self.assertGreater(gaps[0], 0)
        self.assertAlmostEqual(*gaps, delta=1)
        art = [row["art"] for row in card["images"]]
        for texture in ("i_corruption_encyclopedia_backdrop.tga", "i_corruption_encyclopedia_header.tga",
                        "i_encyclopedia_money.tga", "i_encyclopedia_arrow.tga", "i_encyclopedia_arrow_red.tga"):
            self.assertIn(texture, art)
        x, y, width, height = card["rect"]
        self.assertGreater(width, 0)
        self.assertGreater(height, 0)
        self.assertGreaterEqual(x, 0)
        self.assertGreaterEqual(y, 0)
        self.assertLessEqual(x + width, 1281)
        self.assertLessEqual(y + height, 721)

    def test_empty_information_list_shows_no_card(self):
        card = self.capture("corruption-hover-empty")
        self.assertTrue(card["hovered"], card)
        self.assertFalse(card["visible"], card)


AFTER_UNIT_CARD_DRIVER = '''extends SceneTree
# Opens a unit card in the home planet's view, leaves the view, then rests the pointer on an information icon.
var intro_page = %s
var elapsed = 0.0
var stage = "start"
var stage_at = 0.0
var tried = []
var target = null
var target_at = 0.0
var facts = {"unit_card": "", "icon": "", "visible": false, "alpha": 0.0, "error": ""}
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func move(point):
    var motion = InputEventMouseMotion.new()
    motion.position = point
    motion.global_position = point
    Input.parse_input_event(motion)
# The map point farthest from every planet: a wheel notch on a planet would select it instead of the home planet.
func open_map_point():
    var icons = root.find_children("planet_corruption_icon_*", "TextureRect", true, false)
    var best = Vector2(640, 200)
    var best_gap = -1.0
    for x in range(120, 1200, 60):
        for y in range(120, 480, 40):
            var gap = 1.0e9
            for icon in icons:
                if icon.is_visible_in_tree(): gap = min(gap, icon.get_global_rect().get_center().distance_to(Vector2(x, y)))
            if gap > best_gap:
                best_gap = gap
                best = Vector2(x, y)
    return best
func wheel(button):
    var at = open_map_point()
    move(at)
    for down in [true, false]:
        var event = InputEventMouseButton.new()
        event.button_index = button
        event.pressed = down
        event.position = at
        event.global_position = at
        Input.parse_input_event(event)
func escape():
    for down in [true, false]:
        var key = InputEventKey.new()
        key.keycode = KEY_ESCAPE
        key.physical_keycode = KEY_ESCAPE
        key.pressed = down
        Input.parse_input_event(key)
func enter(next):
    stage = next
    stage_at = elapsed
    target = null
    tried = []
func page_open():
    var page = root.find_child("galactic_story_summary", true, false)
    return page != null and page.is_visible_in_tree()
func unit_cells():
    var cells = []
    for pattern in ["Planet_structure_*", "q?_*", "Pad_*"]:
        for node in root.find_children(pattern, "Control", true, false):
            if node.is_visible_in_tree(): cells.append(node)
    return cells
func information_icons():
    var icons = []
    for node in root.find_children("planet_corruption_icon_*", "TextureRect", true, false):
        var at = node.get_global_rect().get_center()
        if node.is_visible_in_tree() and node.get_meta("information_only", false) and at.x > 40 and at.x < 1240 and at.y > 90 and at.y < 520:
            icons.append(node)
    return icons
# Rests the pointer on one candidate after the other until `shown` answers true; each gets `seconds`.
func rest_on(candidates, shown, seconds):
    if target != null and shown.call(): return true
    if target == null or elapsed - target_at > seconds:
        target = null
        for node in candidates.call():
            if node.name in tried: continue
            tried.append(node.name)
            target = node
            target_at = elapsed
            break
        if target == null: finish("no hovered control opened its card in stage " + stage)
        else: move(target.get_global_rect().get_center())
    return false
func unit_card_open():
    var popup = root.find_child("GalacticEncyclopedia", true, false)
    return popup != null and popup.is_visible_in_tree() and popup.modulate.a > 0.95
func information_card():
    return root.find_child("CorruptionInformationCard", true, false)
func information_card_open():
    var card = information_card()
    return card != null and card.is_visible_in_tree()
func finish(error):
    facts["error"] = error
    FileAccess.open(%s, FileAccess.WRITE).store_string(JSON.stringify(facts))
    root.get_texture().get_image().save_png(%s)
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
    stage = "done"
func _process(delta):
    elapsed += delta
    if stage == "done": return false
    if elapsed > 480.0:
        finish("timed out in stage " + stage)
        return false
    match stage:
        "start":
            var clock = root.find_child("b_play_pause", true, false)
            if page_open(): enter("page")
            elif not intro_page and clock != null and clock.is_visible_in_tree() and elapsed > 6.0: enter("zoom in")
        "page":
            if elapsed - stage_at > 2.0:
                escape()
                enter("page closing")
        "page closing":
            if not page_open() and elapsed - stage_at > 2.0: enter("zoom in")
        "zoom in":
            if page_open(): enter("page")
            elif not unit_cells().is_empty() and elapsed - stage_at > 2.0: enter("unit card")
            elif target_at < stage_at or elapsed - target_at > 4.0:
                wheel(MOUSE_BUTTON_WHEEL_UP)
                target_at = elapsed
        "unit card":
            if rest_on(unit_cells, unit_card_open, 1.5):
                facts["unit_card"] = str(target.name)
                enter("zoom out")
        "zoom out":
            if unit_cells().is_empty() and elapsed - stage_at > 3.0: enter("information card")
            elif target_at < stage_at or elapsed - target_at > 4.0:
                wheel(MOUSE_BUTTON_WHEEL_DOWN)
                target_at = elapsed
        "information card":
            if rest_on(information_icons, information_card_open, 2.5):
                facts["icon"] = str(target.name)
                enter("fade")
        "fade":
            # The stock fade takes a quarter of a second.
            if elapsed - stage_at > 2.0:
                facts["visible"] = information_card_open()
                facts["alpha"] = information_card().modulate.a
                finish("")
    return false
'''


class InformationCardAfterUnitCard:
    """WGCI-3, #11306: a unit card shown before must not hold the information card at the start of its fade."""
    CAMPAIGN = "Sandbox_Equal_Footing_Underworld"
    INTRO_PAGE = False
    PAUSED = "yes"

    def mod_arguments(self):
        return []

    def test_information_card_is_opaque_after_a_unit_card(self):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-corruption-after-unit-"))
        report, facts_file, capture, driver = [directory / file for file in
            ("report.json", "facts.json", "capture.png", "driver.gd")]
        driver.write_text(AFTER_UNIT_CARD_DRIVER % ("true" if self.INTRO_PAGE else "false",
            json.dumps(facts_file.as_posix()), json.dumps(capture.as_posix())), encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", self.CAMPAIGN, "--eawr-game-root", support.GAME_ROOT, *self.mod_arguments(),
            "--eawr-galactic-paused", self.PAUSED, "--eawr-lighting", "sh", "--eawr-environment", "map",
            "--eawr-shadows", "on", "--eawr-report", str(report)], cwd=support.ROOT,
            capture_output=True, text=True, timeout=600, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue(facts_file.is_file(), (result.stdout + result.stderr)[-4000:])
        facts = json.loads(facts_file.read_text(encoding="utf-8"))
        print("information card after a unit card:", self.CAMPAIGN, json.dumps(facts))
        self.assertEqual(facts["error"], "", facts)
        self.assertEqual(result.returncode, 0, (result.stdout + result.stderr)[-4000:])
        self.assertTrue(facts["unit_card"] and facts["visible"], facts)
        self.assertGreater(facts["alpha"], 0.99, facts)


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class StockInformationCardAfterUnitCardRuntime(InformationCardAfterUnitCard, unittest.TestCase):
    pass


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT and mods.mod_root(mods.AOTR_ID),
                     "requires GPU viewer, installed FoC and Awakening of the Rebellion")
class ModInformationCardAfterUnitCardRuntime(InformationCardAfterUnitCard, unittest.TestCase):
    # The campaign the ticket was reported from; its intro page pauses the game until it is closed.
    CAMPAIGN = mods.CAMPAIGN
    INTRO_PAGE = True
    PAUSED = "no"

    def mod_arguments(self):
        return ["--eawr-mod-root", mods.mod_root(mods.AOTR_ID)]


if __name__ == "__main__":
    unittest.main()
