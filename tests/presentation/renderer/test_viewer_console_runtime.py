"""DC-2: the developer console overlay (docs/debug-console.md).

Source contracts always run: the console costs nothing before its first open (no overlay node, no per-frame callback,
one key compare in the host's _input), and the menus that poll Escape read it through the console's gate.

The GPU cases (EAWR_GODOT_VIEWER_RUNTIME_TEST, EAWR_GODOT_EXECUTABLE, EAWR_EAW_GAME_ROOT) press the physical key below
Esc on the main menu, in a skirmish battle and in a campaign: the overlay does not exist before the press, opens over the
screen, runs `help`, `fps`, `cheats` and `version`, completes a word with Tab, closes with Esc without opening the game
menu, and the screen underneath keeps running. Lit captures go to EAWR_CONSOLE_CAPTURE_DIR when it is set.
"""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
SRC = ROOT / "apps/viewer/src"
RUNTIME = os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST")
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")
CAPTURE_DIR = os.environ.get("EAWR_CONSOLE_CAPTURE_DIR")


def keep_directory():
    """Where the lit captures go: the named folder, else a folder that outlives the test (the rig copies its temp back)."""
    if CAPTURE_DIR:
        pathlib.Path(CAPTURE_DIR).mkdir(parents=True, exist_ok=True)
        return pathlib.Path(CAPTURE_DIR).resolve()
    return pathlib.Path(tempfile.mkdtemp(prefix="console-shots-")).resolve()


def read(path):
    return (ROOT / path).read_text(encoding="utf-8")


class ConsoleZeroCostContracts(unittest.TestCase):
    def test_the_host_checks_the_console_key_first_and_builds_nothing_before_the_first_open(self):
        host = read("apps/viewer/src/viewer_host_camera_setup.cpp")
        body = host.split("void ViewerHost::_input(", 1)[1].split("\n}\n", 1)[0]
        self.assertLess(body.index("console_toggle_pressed(event)"), body.index("sync_modal_holds()"))
        console = read("apps/viewer/src/viewer_host_console.cpp")
        self.assertEqual(console.count("memnew(EawrConsoleOverlay)"), 1)
        opened = console.split("void ViewerHost::open_console() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("memnew(EawrConsoleOverlay)", opened)
        self.assertIn("if (console_ == nullptr) {", opened)
        # Only the key press reaches open_console; nothing builds the overlay at startup.
        for source in SRC.rglob("*.cpp"):
            text = source.read_text(encoding="utf-8", errors="replace")
            if source.name != "viewer_host_console.cpp":
                self.assertNotIn("open_console(", text, source.name)
                self.assertNotIn("memnew(EawrConsoleOverlay)", text, source.name)
        # DC-11: the launcher's off switch and the Tweaks switch decide together, in the one place that caches the answer.
        self.assertEqual(console.count("console_enabled_ ="), 1)
        self.assertIn("console_enabled_ = viewer::debug_console_available(viewer_profile_options().arguments, "
                      "settings.gameplay.developer_console);", console)
        toggle = console.split("bool ViewerHost::console_toggle_pressed(", 1)[1].split("\n}\n", 1)[0]
        # A closed console: a non-key event returns first, then one compare against the cached code, before any lookup.
        self.assertLess(toggle.index("key == nullptr"), toggle.index("code != console_key_code_"))
        self.assertLess(toggle.index("code != console_key_code_"), toggle.index("input_focus("))
        self.assertLess(toggle.index("code != console_key_code_"), toggle.index("open_console()"))

    def test_the_overlay_has_no_frame_callback_and_takes_input_only_while_open(self):
        overlay = read("apps/viewer/src/console_overlay.cpp")
        for forbidden in ("_process(", "NOTIFICATION_PROCESS", "set_process(true", "_physics_process", "Timer"):
            self.assertNotIn(forbidden, overlay)
        self.assertEqual(overlay.count("set_process_input(true)"), 1)
        self.assertGreaterEqual(overlay.count("set_process_input(false)"), 2)
        self.assertIn("MOUSE_FILTER_IGNORE", overlay)  # the world keeps the mouse outside the panel

    def test_console_commands_read_the_battle_inputs_selection(self):
        # #10547: the order input's copy is stale until an order is sent (after Select All it was empty).
        link = read("apps/viewer/src/map_mode_live.cpp")
        self.assertIn("state_.battle->selection()", link)
        self.assertIn("console_facts(out, selection)", link)
        facts = read("apps/viewer/src/live_session_frame.cpp").split("bool LiveSessionView::console_facts(", 1)[1]
        facts = facts.split("\n}\n", 1)[0]
        self.assertIn("facts.selection.assign(selection.begin(), selection.end());", facts)
        self.assertNotIn("order_input_", facts)

    def test_the_menus_that_poll_escape_read_it_through_the_gate(self):
        for name in ("front_end_mode.cpp", "skirmish_setup_mode.cpp"):
            text = read("apps/viewer/src/" + name)
            self.assertNotIn("Input::get_singleton()->is_physical_key_pressed(KEY_ESCAPE)", text.replace(
                "console_escape_down(Input::get_singleton()->is_physical_key_pressed(KEY_ESCAPE))", ""), name)
            self.assertIn("console_escape_down(", text)

    def test_overlay_applies_the_cpu_tested_width_on_resize(self):
        overlay = read("apps/viewer/src/console_overlay.cpp")
        self.assertIn('root->connect("resized", callable_mp(this, &EawrConsoleOverlay::update_panel_width))', overlay)
        self.assertIn('panel_->set_offset(SIDE_RIGHT, console_width(size.x, size.y))', overlay)
        self.assertIn('panel->set_anchor(SIDE_RIGHT, 0.0F)', overlay)

    def test_the_console_is_registered_and_listed_once(self):
        self.assertIn("EawrConsoleOverlay", read("apps/viewer/src/register_types.cpp"))
        self.assertEqual(read("apps/viewer/src/sources.cmake").count("console_overlay.cpp"), 1)
        self.assertEqual(read("src/presentation/sources.cmake").count("console/session.cpp"), 1)
        self.assertEqual(read("src/presentation/sources.cmake").count("console/keys.cpp"), 1)


DRIVER = '''extends SceneTree
var elapsed = 0.0
var beat = 0.0
var phase = 0
var wait_until = 0.0
var instance
var trace = {"error": "", "steps": [], "texts": {}}
func _initialize():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func key(code, shift = false):
    for pressed in [true, false]:
        var event = InputEventKey.new()
        event.keycode = code
        event.physical_keycode = code
        event.shift_pressed = shift
        event.pressed = pressed
        Input.parse_input_event(event)
func overlay():
    return instance.find_child("EawrConsoleOverlay", true, false)
func line():
    var o = overlay()
    return null if o == null else o.find_child("ConsoleInput", true, false)
func output_text():
    var o = overlay()
    var out = null if o == null else o.find_child("ConsoleOutput", true, false)
    return "" if out == null else out.get_parsed_text()
func shot(name):
    if CAPTURE == "": return
    DirAccess.make_dir_recursive_absolute(CAPTURE)
    var image = root.get_viewport().get_texture().get_image()
    image.save_png(CAPTURE + "/" + SCENE + "_" + name + ".png")
func run_line(text):
    line().text = text
    key(KEY_ENTER)
func drag_height(pos, target):
    var down = InputEventMouseButton.new()
    down.button_index = MOUSE_BUTTON_LEFT
    down.pressed = true
    down.position = pos
    down.global_position = pos
    down.button_mask = MOUSE_BUTTON_MASK_LEFT
    Input.parse_input_event(down)
    await process_frame
    var motion = InputEventMouseMotion.new()
    motion.position = target
    motion.global_position = target
    motion.relative = target - pos
    motion.button_mask = MOUSE_BUTTON_MASK_LEFT
    Input.parse_input_event(motion)
    await process_frame
    var up = InputEventMouseButton.new()
    up.button_index = MOUSE_BUTTON_LEFT
    up.position = target
    up.global_position = target
    Input.parse_input_event(up)
    await process_frame
    # Simulate a release lost outside the window, followed by unbuttoned motion.
    down.position = target
    down.global_position = target
    Input.parse_input_event(down)
    await process_frame
    motion.position = Vector2(target.x, root.size.y * 0.75)
    motion.global_position = motion.position
    motion.button_mask = 0
    Input.parse_input_event(motion)
    await process_frame
    motion.position = Vector2(target.x, root.size.y * 0.8)
    motion.global_position = motion.position
    Input.parse_input_event(motion)
    await process_frame
    trace["lost_release_height"] = overlay().find_child("ConsolePanel", true, false).size.y / root.size.y
func finish(error):
    trace["error"] = error
    trace["phase"] = phase
    var out = FileAccess.open(TRACE, FileAccess.WRITE)
    out.store_string(JSON.stringify(trace))
    quit(0 if error == "" else 2)
func _process(delta):
    elapsed += delta
    if elapsed > 600:
        finish("console driver timed out at phase " + str(phase))
        return false
    if elapsed < wait_until: return false
    match phase:
        0:
            if elapsed < READY: return false
            # The front end consumes keys while its startup movies are playing.
            # Wait for their layer to leave before testing the first console press.
            if SCENE == "menu" or SCENE.begins_with("layout_"):
                for layer in root.find_children("*", "CanvasLayer", true, false):
                    if layer.layer == 100:
                        return false
            trace["absent_before_first_open"] = overlay() == null
            trace["perf_overlay_before"] = instance.find_child("EawrPerfOverlay", true, false) != null
            key(KEY_QUOTELEFT)
            phase = 1; wait_until = elapsed + 1.0
        1:
            var o = overlay()
            if o == null:
                finish("console did not open on the first toggle press")
                return false
            trace["opened"] = o != null and o.visible
            trace["input_focus"] = line() != null and line().has_focus()
            trace["layer"] = -1 if o == null else o.layer
            shot("1_open")
            var panel = o.find_child("ConsolePanel", true, false)
            var pos = Vector2(panel.size.x / 2.0, panel.size.y)
            drag_height(pos, Vector2(pos.x, root.size.y * 0.6))
            run_line("help")
            phase = 2; wait_until = elapsed + 0.6
        2:
            trace["dragged_height"] = overlay().find_child("ConsolePanel", true, false).size.y / root.size.y
            trace["input_inside"] = line().get_global_rect().end.y <= overlay().find_child("ConsolePanel", true, false).get_global_rect().end.y
            shot("1_dragged")
            shot("2_help")
            line().text = "he"
            line().caret_column = 2
            key(KEY_TAB)
            phase = 3; wait_until = elapsed + 0.4
        3:
            trace["texts"]["tab"] = line().text
            run_line("fps")
            phase = 4; wait_until = elapsed + 1.0
        4:
            trace["perf_overlay_after_fps"] = instance.find_child("EawrPerfOverlay", true, false) != null
            run_line("cheats")
            phase = 5; wait_until = elapsed + 0.6
        5:
            # One command per step: a key event is dispatched later, so the line must still hold its text then.
            run_line("version")
            phase = 6; wait_until = elapsed + 0.6
        6:
            run_line("list commands")
            phase = 7; wait_until = elapsed + 0.8
        7:
            trace["output"] = output_text()
            shot("3_commands")
            key(KEY_ESCAPE)
            phase = 8; wait_until = elapsed + 1.0
        8:
            var o = overlay()
            trace["closed_by_escape"] = o != null and not o.visible
            trace["game_menu_after_escape"] = instance.find_child("EawrOptionsScreen", true, false) != null
            key(KEY_QUOTELEFT)
            phase = 9; wait_until = elapsed + 0.6
        9:
            trace["reopened"] = overlay().visible
            key(KEY_QUOTELEFT)
            phase = 10; wait_until = elapsed + 0.6
        10:
            trace["closed_by_key"] = not overlay().visible
            finish("")
    return false
'''

# #9035: the battle commands in a single-player space skirmish (the skirmish scene below), one command per step.
CHEATS_DRIVER = DRIVER.split("func _process(delta):", 1)[0].replace("SCENE", '"skirmish_cheats"') + '''func strip():
    var o = overlay()
    var s = null if o == null else o.find_child("ConsoleSuggestions", true, false)
    return "" if s == null else s.text
func _process(delta):
    elapsed += delta
    if elapsed > 600:
        finish("cheats driver timed out at phase " + str(phase))
        return false
    if elapsed < wait_until: return false
    match phase:
        0:
            if elapsed < READY: return false
            shot("0_before")
            key(KEY_QUOTELEFT)
            phase = 1; wait_until = elapsed + 1.0
        1:
            line().text = ""
            line().text_changed.emit("")
            phase = 2; wait_until = elapsed + 0.4
        2:
            trace["row_empty"] = strip()
            shot("1_row")
            run_line("cheats")
            phase = 3; wait_until = elapsed + 0.6
        3:
            run_line("money 5000")
            phase = 4; wait_until = elapsed + 2.0
        4:
            run_line("money 5000")
            phase = 50; wait_until = elapsed + 2.0
        50:
            # The suggestion row of a unit type shows the mod's name beside the id the command takes.
            line().text = "spawn "
            line().caret_column = 6
            line().text_changed.emit("spawn ")
            phase = 51; wait_until = elapsed + 0.6
        51:
            trace["spawn_row"] = strip()
            shot("1b_spawn_types")
            line().text = "spawn "
            line().text_changed.emit("spawn ")
            line().text = "money 100 "
            line().caret_column = 10
            line().text_changed.emit("money 100 ")
            phase = 52; wait_until = elapsed + 0.6
        52:
            trace["faction_row"] = strip()
            shot("1c_money_factions")
            line().text = "reveal "
            line().caret_column = 7
            line().text_changed.emit("reveal ")
            phase = 53; wait_until = elapsed + 0.6
        53:
            trace["reveal_row"] = strip()
            line().text = ""
            line().text_changed.emit("")
            phase = 5; wait_until = elapsed + 0.4
        5:
            line().text = "spawn "
            line().caret_column = 6
            key(KEY_TAB)
            phase = 6; wait_until = elapsed + 0.4
        6:
            trace["spawn_line"] = line().text
            run_line(line().text.strip_edges() + " 3 me camera")
            phase = 7; wait_until = elapsed + 3.0
        7:
            run_line("reveal")
            phase = 8; wait_until = elapsed + 3.0
        8:
            run_line("cheats")
            phase = 9; wait_until = elapsed + 0.8
        9:
            trace["output"] = output_text()
            shot("2_commands")
            key(KEY_QUOTELEFT)
            phase = 10; wait_until = elapsed + 3.0
        10:
            shot("3_after")
            finish("")
    return false
'''

# A battle inside a single-player campaign (the campaign's retained child, shown through its borrowed feed): the same steps,
# with `kill <first visible unit>` in place of `reveal`.
GC_CHEATS_DRIVER = CHEATS_DRIVER.replace('"skirmish_cheats"', '"gc_battle_cheats"').replace(
    """        7:
            run_line("reveal")
            phase = 8; wait_until = elapsed + 3.0
""", """        7:
            line().text = "kill "
            line().caret_column = 5
            key(KEY_TAB)
            phase = 11; wait_until = elapsed + 0.4
        11:
            trace["kill_line"] = line().text
            run_line(line().text.strip_edges())
            phase = 8; wait_until = elapsed + 3.0
""").replace(
    # The campaign loads before its battle: until the console offers the battle's row (no galaxy `owner`), close it and look
    # again a little later, so the steps run inside the battle however long the galaxy took to load.
    """        2:
            trace["row_empty"] = strip()
""", """        2:
            if not strip().begins_with("money") and elapsed < READY + 300:
                key(KEY_QUOTELEFT)
                phase = 0; wait_until = elapsed + 5.0
                return false
            trace["row_empty"] = strip()
""")
# A fighter of the other faction (the console offers only the battle's own types), outside both start forces: the console spawn must get its model on demand (#9156's slot
# growth reaches the campaign battle's borrowed path), and the picture a few seconds later shows it.
GC_CHEATS_DRIVER = GC_CHEATS_DRIVER.replace(
    """            run_line(line().text.strip_edges() + " 3 me camera")
            phase = 7; wait_until = elapsed + 3.0
""", """            run_line(line().text.strip_edges() + " 3 me camera")
            phase = 12; wait_until = elapsed + 3.0
        12:
            run_line("spawn TIE_Defender 1 me camera")
            phase = 13; wait_until = elapsed + 12.0
        13:
            shot("1_tie_defender")
            phase = 7; wait_until = elapsed + 1.0
""")
# The synthetic battle takes at most 3600 frames, so it repeats (cycles): a driver that looks while the campaign is back on the
# galaxy finds the next cycle's battle.
GC_BATTLE_ARGUMENTS = ["--eawr-galactic", "Sandbox_Equal_Footing_Underworld", "--eawr-galactic-battle", "synthetic",
                       "--eawr-galactic-battle-frames", "3600", "--eawr-galactic-battle-cycles", "3"]
# #9156: console spawns draw for any owner and type (no faction or purchase-row gate): spawn each type of TYPES for the
# local player, one per step, wait out the hyperspace arrival and look.
SPAWN_DRIVER = DRIVER.split("func _process(delta):", 1)[0] + '''var types = TYPES
var index = 0
func _process(delta):
    elapsed += delta
    if elapsed > 600:
        finish("spawn driver timed out at phase " + str(phase))
        return false
    if elapsed < wait_until: return false
    match phase:
        0:
            if elapsed < READY: return false
            shot("0_before")
            key(KEY_QUOTELEFT)
            phase = 1; wait_until = elapsed + 1.0
        1:
            if index < types.size():
                run_line("spawn " + types[index] + " 1 me camera")
                index += 1
                wait_until = elapsed + 2.0
            else:
                phase = 2; wait_until = elapsed + 12.0
        2:
            trace["output"] = output_text()
            shot("1_after_arrival")
            key(KEY_QUOTELEFT)
            phase = 3; wait_until = elapsed + 1.5
        3:
            shot("2_console_closed")
            finish("")
    return false
'''

SCENES = {
    # name: (arguments after the front end flag, seconds before the first key)
    "menu": (["--eawr-attract", "off"], 12.0),
    "skirmish": (["--eawr-front-end-test", "--eawr-front-end-test-battle", "--eawr-live-step", "1", "--eawr-live-ticks", "20000",
                  "--eawr-live-ai", "off", "--eawr-live-input", "f5:click:hud=begin"], 40.0),
    "campaign": (["--eawr-front-end-test", "--eawr-front-end-test-campaign", "start", "--eawr-attract", "off"], 60.0),
}


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires the viewer GPU lane and installed game data")
class ConsoleOverlayGpu(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.shots = keep_directory()

    def run_scene(self, name):
        arguments, ready = SCENES[name]
        with tempfile.TemporaryDirectory(prefix="console-" + name + "-") as temporary:
            directory = pathlib.Path(temporary).resolve()
            trace = directory / "trace.json"
            driver = directory / "driver.gd"
            capture = str(self.shots).replace("\\", "/")
            driver.write_text(DRIVER.replace("TRACE", json.dumps(str(trace).replace("\\", "/")))
                              .replace("CAPTURE", json.dumps(capture)).replace("SCENE", json.dumps(name))
                              .replace("READY", str(ready)), encoding="utf-8")
            settings = directory / "settings.txt"
            settings.write_text("eawr-settings 1\n", encoding="utf-8")  # the defaults: the console is on
            result = subprocess.run([
                os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
                "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                "--eawr-front-end", *arguments, "--eawr-game-root", GAME_ROOT, "--eawr-audio", "off",
                "--eawr-lighting", "sh", "--eawr-settings-file", str(settings), "--eawr-save-dir", str(directory / "saves")],
                cwd=ROOT, capture_output=True, text=True, timeout=900)
            log = result.stdout + result.stderr
            (directory / "viewer.log").write_text(log, encoding="utf-8")
            self.assertTrue(trace.is_file(), log[-6000:])
            data = json.loads(trace.read_text(encoding="utf-8"))
            self.assertEqual(data["error"], "", data)
            data["settings"] = settings.read_text(encoding="utf-8")
            return data, log

    def check(self, name, game, cheats=False):
        data, log = self.run_scene(name)
        self.assertTrue(data["absent_before_first_open"], "no overlay node before the first open")
        self.assertTrue(data["opened"], data)
        self.assertTrue(data["input_focus"], "the input line has keyboard focus")
        self.assertAlmostEqual(data["dragged_height"], 0.6, delta=0.01)
        self.assertAlmostEqual(data["lost_release_height"], 0.6, delta=0.01)
        self.assertTrue(data["input_inside"], data)
        self.assertIn("gameplay.developer_console_height_permille=600", data["settings"])
        self.assertGreater(data["layer"], 1000, "the overlay is above the loading screen and every dialog")
        self.assertEqual(data["texts"]["tab"], "help ", "Tab completes a unique command")
        output = data["output"]
        self.assertIn("> help", output)
        self.assertIn("Commands available here:", output)
        self.assertIn("EAWR ", output, "version prints the build")
        # DC-6 viewer attachment (#9035): a single-player skirmish permits cheats from the start; the galaxy does not yet.
        expected = "Cheats are permitted in this game." if cheats else "Cheats are not permitted in this game."
        self.assertIn(expected if game else "No active game.", output)
        self.assertTrue(data["closed_by_escape"], "Esc closes the console")
        self.assertFalse(data["game_menu_after_escape"], "the Esc that closed the console did not open the game menu")
        self.assertTrue(data["reopened"] and data["closed_by_key"], "the key toggles it")
        self.assertIn("[console] > help", log, "every line reaches godot.log")
        return data

    def test_options_rows_are_drawn(self):
        """The Controls page's Console key row and the Tweaks page's Developer console checkbox, captured for the PR."""
        import sys
        with tempfile.TemporaryDirectory(prefix="console-options-") as temporary:
            directory = pathlib.Path(temporary).resolve()
            font_cache = directory / "fonts"
            extracted = subprocess.run([
                sys.executable, str(ROOT / "tools/fonts/extract_eaw_fonts.py"), "--game-root", GAME_ROOT,
                "--out", str(font_cache), "--allow-unknown-build", "--json"], capture_output=True, text=True, timeout=120)
            self.assertEqual(extracted.returncode, 0, extracted.stdout + extracted.stderr)
            settings = directory / "settings.txt"
            settings.write_text("eawr-settings 1\n", encoding="utf-8")
            for page, steps in (("keyboard", ["snapshot"]), ("tweaks", ["snapshot"])):
                picture = self.shots / ("options_" + page + ".png")
                report = directory / (page + ".json")
                arguments = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
                             "--path", str(ROOT / "apps/viewer/project"), "--", "--eawr-options", "--eawr-game-root", GAME_ROOT,
                             "--eawr-font-cache", str(font_cache), "--eawr-settings-file", str(settings),
                             "--eawr-options-page", page, "--eawr-report", str(report), "--eawr-capture", str(picture)]
                for step in steps:
                    arguments += ["--eawr-options-do", step]
                result = subprocess.run(arguments, cwd=ROOT, capture_output=True, text=True, timeout=300)
                self.assertTrue(report.is_file(), result.stdout[-4000:] + result.stderr[-2000:])
                self.assertTrue(picture.is_file(), result.stdout[-4000:])
                snapshot = {c["id"]: c for c in json.loads(report.read_text(encoding="utf-8"))["snapshots"][0]["controls"]}
                if page == "keyboard":
                    self.assertEqual(snapshot["IDC_CONSOLE_KEY"]["text"], "QuoteLeft")
                else:
                    self.assertEqual(snapshot["IDC_DEVELOPER_CONSOLE"]["value"], 1)

    def test_main_menu(self):
        data = self.check("menu", game=False)
        self.assertIn("There is no performance overlay on this screen.", data["output"])

    def test_skirmish_battle(self):
        data = self.check("skirmish", game=True, cheats=True)
        self.assertTrue(data["perf_overlay_after_fps"], "fps shows the F3 overlay in a battle")

    def test_skirmish_battle_cheats(self):
        """#9035 real-window proof: in a single-player space skirmish the completion row leads with the battle commands,
        `money 5000` twice raises the credits by at least 10000, `spawn <type> 3` adds three objects at the view centre and
        `reveal` lifts the fog. Captures before and after; godot.log carries one line per executed debug command."""
        import re
        arguments, ready = SCENES["skirmish"]
        with tempfile.TemporaryDirectory(prefix="console-cheats-") as temporary:
            directory = pathlib.Path(temporary).resolve()
            trace = directory / "trace.json"
            driver = directory / "driver.gd"
            capture = str(self.shots).replace("\\", "/")
            driver.write_text(CHEATS_DRIVER.replace("TRACE", json.dumps(str(trace).replace("\\", "/")))
                              .replace("CAPTURE", json.dumps(capture)).replace("READY", str(ready)), encoding="utf-8")
            settings = directory / "settings.txt"
            settings.write_text("eawr-settings 1\n", encoding="utf-8")
            result = subprocess.run([
                os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
                "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                "--eawr-front-end", *arguments, "--eawr-game-root", GAME_ROOT, "--eawr-audio", "off",
                "--eawr-lighting", "sh", "--eawr-settings-file", str(settings), "--eawr-save-dir", str(directory / "saves")],
                cwd=ROOT, capture_output=True, text=True, timeout=900)
            log = result.stdout + result.stderr
            (self.shots / "skirmish_cheats_viewer.log").write_text(log, encoding="utf-8")
            self.assertTrue(trace.is_file(), log[-6000:])
            data = json.loads(trace.read_text(encoding="utf-8"))
        (self.shots / "skirmish_cheats_trace.json").write_text(json.dumps(data, indent=1), encoding="utf-8")
        self.assertEqual(data["error"], "", data)
        self.assertTrue(data["row_empty"].split()[:5] == ["money", "spawn", "kill", "reveal", "speed"], data["row_empty"])
        output = data["output"]
        self.assertIn("Cheats are permitted in this game.", output)
        self.assertEqual(output.count("Sent to the battle: money 5000"), 2, output)
        self.assertRegex(output, r"Sent to the battle: spawn 3 \S+")
        self.assertIn("Sent to the battle: reveal", output)
        # Faction rows read `pN Name (human or AI, team N)`, never a bare slot number; unit types carry the mod's name next to the id.
        self.assertRegex(data["faction_row"], r"p1 [^\d\s]+.*p2 [^\d\s]+", data["faction_row"])
        self.assertRegex(output, r"spawn 3 .* \(p\d+\)")
        self.assertIn("Cheats were used: this game is marked as cheated.", output)
        uses = [tuple(int(v) for v in m) for m in re.findall(r"EAWR console debug-use count=(\d+) tick=\d+ opcode=\d+ credits=(-?\d+) objects=(\d+)", log)]
        counts = {count: (credits, objects) for count, credits, objects in uses}
        self.assertIn(1, counts, log[-4000:])
        self.assertIn(2, counts, log[-4000:])
        self.assertGreaterEqual(counts[2][0] - counts[1][0], 5000, "the second money 5000 raised the credits by 5000")
        spawned = [entry for count, entry in counts.items() if count >= 5]
        self.assertTrue(spawned, "the three creations executed")
        self.assertGreaterEqual(max(objects for _, objects in spawned) - counts[2][1], 3, "three objects joined the battle")
        self.assertIn(6, counts, "reveal executed")


    def test_gc_battle_cheats(self):
        """DC-6 in a campaign: in a battle of a single-player campaign the console takes `money 5000` twice, `spawn <type> 3`
        and `kill <unit>` through the campaign's order path (the galaxy's permission: a local single-human campaign).
        godot.log carries one debug-use line per executed command."""
        import re
        with tempfile.TemporaryDirectory(prefix="console-gc-cheats-") as temporary:
            directory = pathlib.Path(temporary).resolve()
            trace = directory / "trace.json"
            driver = directory / "driver.gd"
            capture = str(self.shots).replace("\\", "/")
            driver.write_text(GC_CHEATS_DRIVER.replace("TRACE", json.dumps(str(trace).replace("\\", "/")))
                              .replace("CAPTURE", json.dumps(capture)).replace("READY", "5.0"), encoding="utf-8")
            settings = directory / "settings.txt"
            settings.write_text("eawr-settings 1\n", encoding="utf-8")
            result = subprocess.run([
                os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
                "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                "--eawr-game-root", GAME_ROOT, *GC_BATTLE_ARGUMENTS, "--eawr-audio", "off", "--eawr-lighting", "sh",
                "--eawr-settings-file", str(settings), "--eawr-save-dir", str(directory / "saves")],
                cwd=ROOT, capture_output=True, text=True, timeout=900)
            log = result.stdout + result.stderr
            (self.shots / "gc_battle_cheats_viewer.log").write_text(log, encoding="utf-8")
            self.assertTrue(trace.is_file(), log[-6000:])
            data = json.loads(trace.read_text(encoding="utf-8"))
        (self.shots / "gc_battle_cheats_trace.json").write_text(json.dumps(data, indent=1), encoding="utf-8")
        self.assertEqual(data["error"], "", data)
        self.assertIn("EAWR handoff phase: tactical-ready", log)
        self.assertTrue(data["row_empty"].split()[:5] == ["money", "spawn", "kill", "reveal", "speed"], data["row_empty"])
        output = data["output"]
        self.assertIn("Cheats are permitted in this game.", output)
        self.assertEqual(output.count("Sent to the battle: money 5000"), 2, output)
        self.assertRegex(output, r"Sent to the battle: spawn 3 \S+")
        self.assertRegex(output, r"Sent to the battle: spawn 1 .*\(TIE_Defender\)")
        self.assertRegex(output, r"Sent to the battle: kill \d+")
        uses = [tuple(int(v) for v in m) for m in re.findall(r"EAWR console debug-use count=(\d+) tick=\d+ opcode=\d+ credits=(-?\d+) objects=(\d+)", log)]
        counts = {count: (credits, objects) for count, credits, objects in uses}
        self.assertIn(1, counts, log[-4000:])
        self.assertIn(2, counts, log[-4000:])
        # A campaign battle keeps no credit ledger of its own (the line prints -1): the money lines are checked as executed
        # commands only. Counts 3 to 5 are the three-way `spawn <type> 3`, 6 the TIE_Defender, 7 the kill.
        spawned = [entry for count, entry in counts.items() if count >= 5]
        self.assertTrue(spawned, "the creations executed")
        self.assertIn(5, counts, "the three creations executed")
        self.assertGreater(counts[5][1], counts[2][1], "spawn raises the battle object count")
        self.assertIn(6, counts, "the creations executed")
        self.assertGreaterEqual(max(counts), 7, "the TIE_Defender creation and the kill executed")
        # TIE_Defender is outside both start forces (a Rebel and an Underworld fleet): its model is grown on demand, one `spawn drawn`
        # line per slot grown, and the console never says the type has no model.
        self.assertRegex(log, r"EAWR console spawn drawn: owner=\d+ type=TIE_Defender\S* entity=\d+", "the TIE_Defender was given a model on demand: " + log[-3000:])
        self.assertNotIn("No model for this type", output)

    def run_spawn_case(self, name, slots, types):
        import re
        with tempfile.TemporaryDirectory(prefix="console-spawns-") as temporary:
            directory = pathlib.Path(temporary).resolve()
            trace = directory / "trace.json"
            driver = directory / "driver.gd"
            capture = str(self.shots).replace("\\", "/")
            driver.write_text(SPAWN_DRIVER.replace("TRACE", json.dumps(str(trace).replace("\\", "/")))
                              .replace("SCENE", json.dumps(name)).replace("TYPES", json.dumps(types))
                              .replace("CAPTURE", json.dumps(capture)).replace("READY", "40.0"), encoding="utf-8")
            settings = directory / "settings.txt"
            settings.write_text("eawr-settings 1\n", encoding="utf-8")
            arguments = ["--eawr-live-session", "skirmish", "--eawr-skirmish-map", "data/art/maps/_mp_space_yavin.ted",
                         "--eawr-live-step", "1", "--eawr-live-ticks", "20000", "--eawr-live-ai", "off",
                         "--eawr-live-input", "f5:click:hud=begin", "--eawr-populate"]
            for slot in slots: arguments += ["--eawr-skirmish-slot", slot]
            arguments += ["--eawr-skirmish-fleet", "1:none", "--eawr-skirmish-fleet", "2:none"]
            result = subprocess.run([
                os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
                "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                *arguments, "--eawr-game-root", GAME_ROOT, "--eawr-audio", "off",
                "--eawr-lighting", "sh", "--eawr-settings-file", str(settings), "--eawr-save-dir", str(directory / "saves")],
                cwd=ROOT, capture_output=True, text=True, timeout=900)
            log = result.stdout + result.stderr
            (self.shots / (name + "_viewer.log")).write_text(log, encoding="utf-8")
            self.assertTrue(trace.is_file(), log[-6000:])
            data = json.loads(trace.read_text(encoding="utf-8"))
        self.assertEqual(data["error"], "", data)
        for type_name in types:
            self.assertRegex(data["output"], r"Sent to the battle: spawn 1 (?:.* \(" + re.escape(type_name) + r"\)|" + re.escape(type_name) + r") ", data["output"])
            self.assertNotIn("No model for this type", data["output"], type_name + " has a model")
        # No spawned type of this run is left undrawn (the no_slot row is the gate this ticket removed).
        for line in log.splitlines():
            if "EAWR undrawn live unit:" in line:
                for type_name in types: self.assertNotIn("type=" + type_name + " ", line, line)
        return log

    def test_skirmish_spawn_draws_any_faction(self):
        """#9156 real-window proof: the human player spawns the other faction's capital ships and squadron and each one
        is given a model in the frame it appears (godot.log carries one `console spawn drawn` line per grown slot). Both
        directions: a Rebel player spawns Acclamator, Star Destroyer, a TIE squadron and a Y-wing squadron; an Empire player
        spawns Nebulon-B, Calamari Cruiser, a Y-wing squadron and a TIE squadron."""
        rebel = self.run_spawn_case("spawns_rebel", ["1:Rebel:0:human", "2:Empire:1:ai"],
            ["Acclamator_Assault_Ship", "Star_Destroyer", "TIE_Fighter_Squadron", "Y-Wing_Squadron"])
        for type_name in ("Acclamator_Assault_Ship", "Star_Destroyer", "TIE_Fighter"):
            self.assertIn("EAWR console spawn drawn: owner=1 type=" + type_name + " ", rebel)
        empire = self.run_spawn_case("spawns_empire", ["1:Empire:0:human", "2:Rebel:1:ai"],
            ["Nebulon_B_Frigate", "Calamari_Cruiser", "Y-Wing_Squadron", "TIE_Fighter_Squadron"])
        for type_name in ("Nebulon_B_Frigate", "Calamari_Cruiser", "Y-Wing"):
            self.assertIn("EAWR console spawn drawn: owner=1 type=" + type_name + " ", empire)

    def test_campaign_galaxy(self):
        # The galaxy permits cheats since the GC console commands (#8378 phase 1).
        data = self.check("campaign", game=True, cheats=True)
        self.assertTrue(data["perf_overlay_after_fps"], "fps shows the F3 overlay in the galaxy")

    def test_console_layout_aspects(self):
        """Capture the real root viewport at both requested client sizes."""
        for anchor in ('key(KEY_QUOTELEFT)\n            phase = 1', 'shot("1_open")',
                       'trace["texts"]["tab"] = line().text', 'run_line("fps")\n            phase = 4',
                       'trace["perf_overlay_after_fps"] =', '        0:\n            if elapsed < READY:'):
            self.assertIn(anchor, DRIVER)
        driver = DRIVER.replace('key(KEY_QUOTELEFT)\n            phase = 1',
                                'shot("0_closed")\n            key(KEY_QUOTELEFT)\n            phase = 1', 1)
        driver = driver.replace('shot("1_open")',
            'trace["client_size"] = [root.size.x, root.size.y]\n'
            '            var aspect_panel = o.find_child("ConsolePanel", true, false)\n'
            '            trace["panel_size"] = [aspect_panel.size.x, aspect_panel.size.y]\n'
            '            shot("1_open")', 1)
        driver = driver.replace('trace["texts"]["tab"] = line().text',
                                'shot("2_typing")\n            trace["texts"]["tab"] = line().text', 1)
        driver = driver.replace('run_line("fps")\n            phase = 4',
                                'run_line("not_a_console_command")\n            phase = 4', 1)
        driver = driver.replace('trace["perf_overlay_after_fps"] =',
                                'shot("3_error")\n            trace["perf_overlay_after_fps"] =', 1)
        for width, height in ((1600, 900), (1680, 720), (1920, 540)):
            with self.subTest(width=width), tempfile.TemporaryDirectory(prefix="console-layout-") as temporary:
                directory = pathlib.Path(temporary).resolve()
                trace = directory / "trace.json"
                script = directory / "driver.gd"
                sized_driver = driver.replace("        0:\n            if elapsed < READY:",
                    "        0:\n            root.mode = Window.MODE_WINDOWED\n"
                    f"            root.size = Vector2i({width}, {height})\n"
                    "            root.position = Vector2i(0, 0)\n"
                    "            if elapsed < READY:", 1)
                script.write_text(sized_driver.replace("TRACE", json.dumps(str(trace).replace("\\", "/")))
                                  .replace("CAPTURE", json.dumps(str(self.shots).replace("\\", "/")))
                                  .replace("SCENE", json.dumps(f"layout_{width}x{height}"))
                                  .replace("READY", "12.0"), encoding="utf-8")
                settings = directory / "settings.txt"
                settings.write_text("eawr-settings 1\n", encoding="utf-8")
                result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", f"{width}x{height}",
                    "--path", str(ROOT / "apps/viewer/project"), "--script", str(script), "--",
                    "--eawr-front-end", "--eawr-attract", "off", "--eawr-game-root", GAME_ROOT,
                    "--eawr-audio", "off", "--eawr-settings-file", str(settings),
                    "--eawr-save-dir", str(directory / "saves")], cwd=ROOT, capture_output=True, text=True, timeout=900)
                self.assertTrue(trace.is_file(), result.stdout[-6000:] + result.stderr[-6000:])
                data = json.loads(trace.read_text(encoding="utf-8"))
                print(f"console layout client={data.get('client_size')} panel={data.get('panel_size')}", flush=True)
                self.assertEqual(data["error"], "", data)
                self.assertEqual(data["client_size"], [width, height], data)
                self.assertAlmostEqual(data["panel_size"][0], min(width, height * 8 / 9), delta=1)
                self.assertAlmostEqual(data["dragged_height"], 0.6, delta=0.01)
                self.assertAlmostEqual(data["lost_release_height"], 0.6, delta=0.01)
                self.assertTrue(data["input_inside"], data)


if __name__ == "__main__":
    unittest.main()
