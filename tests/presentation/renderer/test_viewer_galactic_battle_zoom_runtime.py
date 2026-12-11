"""#10158, #10200 / WGUI-129, WGUI-189: the camera flight after Begin, with a real click in the stock Gateways campaign.

The Rebel fleet attacks Byss. Three starts: the overview away from Byss (the combined flight and its fade, black well
before the flight ends), the view already on Byss through the planet search (no zoom and no fade), and a planet close-up of
Bespin (the view jumps to a close-up of Byss and keeps it while the flight and fade run). Where the fade runs, the frame at
its end is black all over, HUD included. Each run saves the frames after
the click beside the sampled fade, for the eye check.
"""
import json
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

from tests.presentation.renderer import planet_finder_layer

try:
    from . import test_viewer_planet_hud_runtime as support
    from .campaign_space_cases import qualified_campaign_arguments
except ImportError:
    import test_viewer_planet_hud_runtime as support
    from campaign_space_cases import qualified_campaign_arguments

DRIVER = r'''extends SceneTree
var instance
var elapsed = 0.0
var stage = 0
var stage_at = 0.0
var released_at = 0
var next_picture = 0
var pictures = []
var black_frame
var facts = {"samples": []}
const MODE = @@MODE@@
const OUT = @@OUT@@
const EMPTY = Vector2(16, 350)
func _initialize():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func control(name):
    return instance.find_child(name, true, false)
func mouse_move(point):
    var event = InputEventMouseMotion.new()
    event.position = point
    event.global_position = point
    Input.parse_input_event(event)
func mouse_button(point, index, pressed):
    var event = InputEventMouseButton.new()
    event.position = point
    event.global_position = point
    event.button_index = index
    event.pressed = pressed
    Input.parse_input_event(event)
func click(point):
    mouse_move(point)
    mouse_button(point, MOUSE_BUTTON_LEFT, true)
    mouse_button(point, MOUSE_BUTTON_LEFT, false)
func tap(code, unicode_value = 0, ctrl = false):
    for down in [true, false]:
        var event = InputEventKey.new()
        event.keycode = code
        event.physical_keycode = code
        event.unicode = unicode_value if down else 0
        event.ctrl_pressed = ctrl
        event.pressed = down
        Input.parse_input_event(event)
func picture():
    return root.get_texture().get_image()
func brightest(image):
    # The largest colour channel (0..255) of the picture, without its alpha.
    var colour = image.duplicate()
    colour.convert(Image.FORMAT_RGB8)
    var black = Image.create_empty(colour.get_width(), colour.get_height(), false, Image.FORMAT_RGB8)
    return colour.compute_image_metrics(black, false)["max"]
func finish(error):
    if black_frame != null:
        black_frame.save_png(OUT + "/black.png")
        facts["black_brightest"] = brightest(black_frame)
    for index in pictures.size():
        pictures[index][1].save_png(OUT + "/flight-%02d-%04dms.png" % [index, pictures[index][0]])
    facts["error"] = error
    var file = FileAccess.open(OUT + "/facts.json", FileAccess.WRITE)
    file.store_string(JSON.stringify(facts))
    file.close()
    instance.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit(0 if error == "" else 2)
func advance(next):
    stage = next
    stage_at = elapsed
func _process(delta):
    elapsed += delta
    if released_at > 0:
        var since = int((Time.get_ticks_usec() - released_at) / 1000)
        var fade = control("conflict_zoom_fade")
        var alpha = fade.modulate.a if fade != null and fade.is_visible_in_tree() else 0.0
        facts["samples"].append([since, alpha])
        # The frame on screen when the fade is complete, while the galaxy HUD is still the shown screen.
        if black_frame == null and alpha >= 0.999:
            black_frame = picture()
            facts["black_hud_shown"] = control("b_play_pause").is_visible_in_tree()
        if since >= next_picture:
            pictures.append([since, picture()])
            next_picture = since + 100
        if since > 2000 or root.find_child("CampaignSpaceBattleReady", true, false) != null:
            released_at = 0
            finish("")
        return false
    if elapsed > 240:
        finish("the pending prompt never became ready (stage %d)" % stage)
        return false
    if stage == 0:
        var clock = control("b_play_pause")
        if clock == null or not clock.is_visible_in_tree(): return false
        advance(1)
    elif stage == 1 and elapsed - stage_at > 1.0:
        # A wheel notch at the authored pullback enters the selected home planet's close-up.
        if MODE == "closeup":
            mouse_move(EMPTY)
            mouse_button(EMPTY, MOUSE_BUTTON_WHEEL_UP, true)
            mouse_button(EMPTY, MOUSE_BUTTON_WHEEL_UP, false)
        advance(2)
    elif stage == 2:
        var button = control("choice_button_left")
        if button == null or not button.is_visible_in_tree() or button.is_disabled(): return false
        advance(3 if MODE == "centred" else 6)
    elif stage == 3 and elapsed - stage_at > 0.5:
        tap(KEY_F, 0, true)
        advance(4)
    elif stage == 4 and elapsed - stage_at > 1.0:
        var edit = control("IDC_PLANET_SEARCH_TEXT")
        if edit == null or not edit.is_visible_in_tree():
            finish("the planet search did not open")
            return false
        click(edit.get_global_rect().get_center())
        for character in "byss": tap(character.to_upper().unicode_at(0), character.unicode_at(0))
        advance(5)
    elif stage == 5 and elapsed - stage_at > 1.5:
        # Enter filters and picks in one step: the proof's wait at the prompt skips the search's per-frame filtering.
        tap(KEY_ENTER)
        tap(KEY_ESCAPE)
        advance(6)
    elif stage == 6 and elapsed - stage_at > 1.5:
        var button = control("choice_button_left")
        var before = picture()
        before.save_png(OUT + "/before.png")
        facts["before_hud_brightest"] = brightest(before.get_region(Rect2i(control("b_play_pause").get_global_rect())))
        mouse_move(button.get_global_rect().get_center())
        advance(7)
    elif stage == 7 and elapsed - stage_at > 0.4:
        var point = control("choice_button_left").get_global_rect().get_center()
        mouse_button(point, MOUSE_BUTTON_LEFT, true)
        advance(8)
    elif stage == 8 and elapsed - stage_at > 0.2:
        var point = control("choice_button_left").get_global_rect().get_center()
        mouse_button(point, MOUSE_BUTTON_LEFT, false)
        released_at = Time.get_ticks_usec()
    return false
'''


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class BattleZoomRuntime(unittest.TestCase):
    def begin(self, mode):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-battle-zoom-%s-" % mode))
        layer = directory / "layer"
        (layer / "Data/XML").mkdir(parents=True)
        shutil.copyfile(support.ROOT / "tools/revised_planet_search/RevisedPlanetSearch.xml",
                        layer / "Data/XML/RevisedPlanetSearch.xml")
        planet_finder_layer.install_art(layer)
        driver, report = directory / "driver.gd", directory / "report.json"
        driver.write_text(DRIVER.replace("@@MODE@@", json.dumps(mode)).replace("@@OUT@@", json.dumps(directory.as_posix())),
                          encoding="utf-8")
        result = subprocess.run([
            os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1600x900",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-game-root", support.GAME_ROOT, "--eawr-mod-root", str(layer), "--eawr-lighting", "sh",
            "--eawr-environment", "map", "--eawr-shadows", "on", "--eawr-report", str(report)]
            + qualified_campaign_arguments("prompt-save"),
            cwd=support.ROOT, capture_output=True, text=True, timeout=900)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue((directory / "facts.json").is_file(), result.stdout + result.stderr)
        facts = json.loads((directory / "facts.json").read_text(encoding="utf-8"))
        self.assertEqual(facts["error"], "", facts)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(data["failure"], "")
        zoom = data["conflict_zoom"]
        byss = next(row for row in data["planets"] if "byss" in row["name"].casefold())
        black = next((time for time, alpha in facts["samples"] if alpha >= 0.99), None)
        print("battle zoom", mode, zoom, "black after ms:", black, "captures:", directory)
        self.assertTrue(zoom["done"], zoom)
        self.assertEqual(zoom["planet"], byss["id"], zoom)
        self.assertEqual(zoom["selected"], byss["id"], "the flight selects the contested planet: %s" % zoom)
        return zoom, byss, facts, black

    def assert_hud_black(self, facts):
        # WGUI-189: the black covers the HUD with the world. The system cursor is not part of the viewport picture.
        self.assertGreater(facts["before_hud_brightest"], 60, "the clock button is on screen before Begin")
        self.assertTrue(facts.get("black_hud_shown"), "the galaxy HUD was still the shown screen")
        self.assertLessEqual(facts["black_brightest"], 2, "no part of the HUD shows through the completed fade")

    def assert_on(self, pose, planet):
        for axis in (0, 1):
            self.assertAlmostEqual(pose["target"][axis], planet["position"][axis], delta=0.05, msg=str(pose))

    def test_overview_flight_fades_out_before_it_arrives(self):
        zoom, byss, facts, black = self.begin("overview")
        self.assertEqual((zoom["state_before"], zoom["state_after"]), ("overview", "overview"), zoom)
        self.assert_on(zoom["after"], byss)
        self.assertLess(zoom["after"]["distance"], 0.3 * zoom["before"]["distance"], zoom)
        self.assertGreater(zoom["scroll_seconds"], 0.6, zoom)
        # Stock data: 0.25 s in, then a 0.5625 s fade on the doubled clock; the click-to-flight delay adds to it.
        self.assertIsNotNone(black)
        self.assertGreater(black, 400)
        self.assertLess(black, 800)
        self.assert_hud_black(facts)

    def test_a_view_already_on_the_planet_neither_zooms_nor_fades(self):
        zoom, byss, facts, _ = self.begin("centred")
        self.assert_on(zoom["before"], byss)
        self.assertEqual(zoom["scroll_seconds"], 0, zoom)
        self.assertEqual(zoom["fade"], 0, zoom)
        self.assertAlmostEqual(zoom["after"]["distance"], zoom["before"]["distance"], delta=0.01, msg=str(zoom))
        self.assertAlmostEqual(zoom["after"]["pitch"], zoom["before"]["pitch"], delta=0.01, msg=str(zoom))
        self.assertEqual(max((alpha for _, alpha in facts["samples"]), default=0), 0)

    def test_a_planet_close_up_keeps_its_view_while_it_fades(self):
        zoom, byss, facts, black = self.begin("closeup")
        self.assertEqual((zoom["state_before"], zoom["state_after"]), ("focused", "focused"), zoom)
        # The close-up of the contested planet, not the overview's flight pose.
        self.assertAlmostEqual(zoom["after"]["target"][0], byss["position"][0], delta=0.05, msg=str(zoom))
        self.assertLess(zoom["after"]["distance"], 100.0, zoom)
        self.assertGreater(zoom["scroll_seconds"], 0.6, zoom)
        self.assertIsNotNone(black)
        self.assertGreater(black, 400)
        self.assertLess(black, 800)
        self.assert_hud_black(facts)


if __name__ == "__main__":
    unittest.main()
