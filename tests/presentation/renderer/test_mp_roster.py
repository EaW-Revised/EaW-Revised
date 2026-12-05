"""MP roster strip and P panel (docs/ui/mp-match-hud.md MPR-01..06).

Source contracts always run: P is the key map's TOGGLE_PLAYER_LIST row with a consumer, the battle input counts its presses
and never sends a command, the roster follows the interface switch and the session publishes the per-seat view. The GPU case
(EAWR_GODOT_VIEWER_RUNTIME_TEST, EAWR_GODOT_EXECUTABLE, EAWR_EAW_GAME_ROOT) runs a real interactive window of 1600x900 (16:9) and
1680x720 (21:9) on the fake multiplayer session (--eawr-live-lan-test), with the shipped RevisedMpRoster.xml mounted as a Revised
layer: the strip, the strip after P (the detail panel) and the strip after the interface switch hid the shell. The root viewport is
read back (no capture pin). With EAWR_REMAKE_MOD_ROOT set, Republic at War (the sibling mod folder) gets the strip and the P panel in capture runs (the
pinned 1280x720 viewport: a map camera config names its map by hash, so an interactive window cannot start on a mod's map). Pictures go to
EAWR_MP_ROSTER_CAPTURE_DIR when it is set.
"""
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))
RUNTIME = os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST")
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")
CAPTURE_DIR = os.environ.get("EAWR_MP_ROSTER_CAPTURE_DIR")
LAYOUT_FILE = os.environ.get("EAWR_MP_ROSTER_LAYOUT_FILE")  # a layer file to try instead of the shipped one
LAN_STATE = os.environ.get("EAWR_MP_ROSTER_LAN_STATE", "paused")


def read(path):
    return (ROOT / path).read_text(encoding="utf-8")


class MpRosterContracts(unittest.TestCase):
    def test_the_player_list_key_has_a_consumer_and_sends_no_command(self):
        table = read("include/eawr/presentation/ui/key_map_table.inc")
        self.assertIn('"TOGGLE_PLAYER_LIST", "IDC_EDIT_TOGGLE_PLAYER_LIST", 4, 80, 0, "P", "", "player list"', table)
        self.assertIn('{"TOGGLE_PLAYER_LIST", BattleKeyAction::player_list}', read("src/presentation/ui/key_map.cpp"))
        commands = read("apps/viewer/src/battle_input_commands.cpp")
        body = commands.split("Action::player_list) {", 1)[1].split("}", 1)[0]
        self.assertIn("++player_list_presses_", body)
        self.assertIn("return true;", body)
        self.assertNotIn("issue", body)

    def test_the_roster_follows_the_interface_switch_and_takes_no_input(self):
        hud = read("apps/viewer/src/map_mode_hud.cpp")
        self.assertIn("roster_display_state != ui::PlayerRosterView::hidden && !InterfaceSwitch::instance().hidden()", hud)
        source = read("src/presentation/godot/ui/tactical_hud_mp_roster.cpp")
        self.assertIn("MOUSE_FILTER_IGNORE", source)
        self.assertNotIn("MOUSE_FILTER_STOP", source)

    def test_the_session_publishes_the_roster_and_keeps_departures(self):
        view = read("src/platform/net/lan_match.hpp")
        self.assertIn("struct LanRosterSeat", view)
        self.assertIn("std::vector<LanRosterSeat> roster;", view)
        drive = read("src/platform/net/lan_match_drive_session.cpp")
        self.assertIn("departed_seats_.push_back(event.key.seat)", drive)
        self.assertIn("view_.roster.push_back(std::move(row))", drive)


REAL_DRIVER = '''extends SceneTree
var elapsed = 0.0
var phase = 0
var wait_until = 0.0
var instance
var trace = {"error": "", "shots": {}, "roster": {}}
func _initialize():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func find(node, wanted):
    if str(node.name) == wanted: return node
    for child in node.get_children():
        var found = find(child, wanted)
        if found != null: return found
    return null
func count_visible(node, wanted):
    var count = 1 if str(node.name).begins_with(wanted) and node.is_visible_in_tree() else 0
    for child in node.get_children(): count += count_visible(child, wanted)
    return count
func shell():
    var node = find(root, "EawrTacticalHudMask")
    return null if node == null else node.is_visible_in_tree()
func roster(name):
    var node = find(root, "EawrMpRoster")
    var info = {"present": node != null}
    if node != null:
        info["visible"] = node.is_visible_in_tree()
        info["rect"] = [node.position.x, node.position.y, node.size.x, node.size.y]
        info["icons"] = count_visible(node, "EawrMpRosterFactionIcon")
        info["rows"] = {}
        for child in node.get_children():
            if child.has_meta("eawr_roster_player") and child.is_visible_in_tree():
                var player = str(child.get_meta("eawr_roster_player"))
                info["rows"][player] = {"faction": str(child.get_meta("eawr_roster_faction")), "team": child.get_meta("eawr_roster_has_team"), "icon": str(child.name).begins_with("EawrMpRosterFactionIcon")}
    trace["roster"][name] = info
func shot(name):
    DirAccess.make_dir_recursive_absolute(CAPTURE)
    var image = root.get_viewport().get_texture().get_image()
    trace["shots"][name] = [image.get_width(), image.get_height()]
    roster(name)
    image.save_png(CAPTURE + "/" + SCENE + "_" + name + ".png")
func key(code):
    for pressed in [true, false]:
        var event = InputEventKey.new()
        event.keycode = code
        event.physical_keycode = code
        event.pressed = pressed
        Input.parse_input_event(event)
func finish(error):
    trace["error"] = error
    trace["phase"] = phase
    trace["client_size"] = [root.size.x, root.size.y]
    var out = FileAccess.open(TRACE, FileAccess.WRITE)
    out.store_string(JSON.stringify(trace))
    quit(0 if error == "" else 2)
func _process(delta):
    elapsed += delta
    if elapsed > 420:
        finish("driver timed out at phase " + str(phase))
        return false
    if elapsed < wait_until: return false
    if phase == 0:
        root.mode = Window.MODE_WINDOWED
        root.size = Vector2i(WIDTH, HEIGHT)
        root.position = Vector2i(0, 0)
        phase = 1
        wait_until = elapsed + READY
    elif phase == 1:
        if shell() != true:
            wait_until = elapsed + 2.0
            return false
        wait_until = elapsed + 6.0
        phase = 2
    elif phase == 2:
        shot("strip")
        key(KEY_P)
        phase = 3
        wait_until = elapsed + 2.0
    elif phase == 3:
        shot("panel")
        key(KEY_P)
        phase = 4
        wait_until = elapsed + 2.0
    elif phase == 4:
        shot("strip_again")
        key(KEY_P)
        phase = 5
        wait_until = elapsed + 2.0
    elif phase == 5:
        shot("closed_again")
        key(KEY_P)
        key(KEY_I)
        phase = 6
        wait_until = elapsed + 2.0
    elif phase == 6:
        shot("interface_hidden")
        finish("")
    return false
'''


@unittest.skipUnless(RUNTIME and GAME_ROOT and os.environ.get("EAWR_GODOT_EXECUTABLE"),
                     "requires the rig viewer and installed FoC data")
class MpRosterRealWindow(unittest.TestCase):
    """Real interactive windows (no capture pin) on the fake multiplayer session: strip, P panel, strip, interface hidden."""

    @classmethod
    def setUpClass(cls):
        cls.shots = pathlib.Path(CAPTURE_DIR).resolve() if CAPTURE_DIR else pathlib.Path(tempfile.mkdtemp(prefix="mp-roster-"))
        cls.shots.mkdir(parents=True, exist_ok=True)

    def _drive(self, scene, width, height, mod_arguments=(), lan_state=None):
        with tempfile.TemporaryDirectory(prefix="mp-roster-") as temporary:
            directory = pathlib.Path(temporary).resolve()
            layer_xml = directory / "revised" / "Data" / "XML"
            layer_xml.mkdir(parents=True)
            shutil.copyfile(pathlib.Path(LAYOUT_FILE) if LAYOUT_FILE else ROOT / "tools/revised_build_tray/RevisedMpRoster.xml",
                            layer_xml / "RevisedMpRoster.xml")
            settings = directory / "settings.txt"
            settings.write_text("\n".join(["eawr-settings 1", "revised_layer_enabled=1",
                                           "revised_layer_path=" + (directory / "revised").as_posix()]) + "\n", encoding="utf-8")
            trace, driver = directory / "trace.json", directory / "driver.gd"
            text = REAL_DRIVER
            for name, value in (("TRACE", trace), ("CAPTURE", self.shots)):
                text = text.replace(name, json.dumps(str(value).replace("\\", "/")))
            text = text.replace("SCENE", json.dumps(scene)).replace("WIDTH", str(width)).replace("HEIGHT", str(height))
            text = text.replace("READY", "20.0")
            driver.write_text(text, encoding="utf-8")
            camera = ROOT / "apps/viewer/project/config/coruscant-live-session-camera.xml"
            # The stock camera file is pinned to stock Coruscant's hash. A mod may
            # replace that map, so let the live session derive its own camera there.
            modded = "--eawr-mod-root" in mod_arguments
            camera_arguments = () if modded else ("--eawr-map-camera-config", str(camera))
            map_path = "data/art/maps/korriban.ted" if modded else "data/art/maps/_mp_space_coruscant.ted"
            result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", f"{width}x{height}",
                                     "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                                     "--eawr-map", map_path, *camera_arguments,
                                     "--eawr-populate", "--eawr-live-session", "skirmish" if modded else "m2", "--eawr-live-ai", "off",
                                     "--eawr-camera-interactive", "--eawr-live-lan-test", lan_state or LAN_STATE,
                                     "--eawr-live-input", "f5:click:hud=begin", "--eawr-lighting", "sh", "--eawr-environment", "map",
                                     *mod_arguments, "--eawr-game-root", GAME_ROOT, "--eawr-audio", "off",
                                     "--eawr-settings-file", str(settings), "--eawr-save-dir", str(directory / "saves")],
                                    cwd=ROOT, capture_output=True, text=True, timeout=900)
            (self.shots / f"{scene}.log").write_text(result.stdout + result.stderr, encoding="utf-8")
            self.assertTrue(trace.is_file(), (result.stdout + result.stderr)[-6000:])
            data = json.loads(trace.read_text(encoding="utf-8"))
            (self.shots / f"{scene}.json").write_text(json.dumps(data, indent=1), encoding="utf-8")
            print(f"{scene}: client={data.get('client_size')} roster={data.get('roster')}", flush=True)
            self.assertEqual(data["error"], "", data)
            self.assertEqual(data["client_size"], [width, height], data)
            for size in data["shots"].values():
                self.assertEqual(size, [width, height], data)
            roster = data["roster"]
            self.assertFalse(roster["strip"].get("visible", False), data)
            self.assertTrue(roster["panel"].get("visible"), data)
            self.assertTrue(roster["strip_again"].get("visible"), data)
            expected = {"roster_four": 4, "roster_left": 3, "roster_factions": 3}.get(lan_state, 2)
            self.assertEqual(roster["panel"].get("icons"), expected, data)
            self.assertEqual(roster["strip_again"].get("icons"), expected, data)
            if lan_state == "roster_factions":
                expected_rows = {"1": ("Rebel", True), "2": ("Empire", True),
                                 "3": ("Rebel", True), "101": ("", False)}
                for view in ("panel", "strip_again"):
                    self.assertEqual({key: (row["faction"], row["icon"]) for key, row in roster[view]["rows"].items()}, expected_rows, data)
                    self.assertTrue(roster[view]["rows"]["101"]["team"], data)
            if lan_state == "roster_four":
                for view in ("panel", "strip_again"):
                    self.assertTrue(roster[view]["rows"]["102"]["team"], data)
            self.assertFalse(roster["closed_again"].get("visible", False), data)
            self.assertFalse(roster["interface_hidden"].get("visible"), "the roster hides with the interface")
            for name in ("panel", "strip_again"):
                x, y, w, h = roster[name]["rect"]
                self.assertTrue(0 <= x and x + w <= width and 0 <= y and y + h <= height, (name, data))
            return data

    def test_stock_real_windows(self):
        for width, height in ((1600, 900), (2560, 1080)):
            for count, state in ((2, "paused"), (4, "roster_four")):
                with self.subTest(width=width, count=count):
                    self._drive(f"stock_{count}_{width}x{height}", width, height, lan_state=state)

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_ROOT"), "needs the installed Remake mod")
    def test_remake_real_windows(self):
        mod = ("--eawr-mod-root", os.environ["EAWR_REMAKE_MOD_ROOT"])
        for width, height in ((1600, 900), (2560, 1080)):
            for count, state in ((2, "paused"), (4, "roster_four")):
                with self.subTest(width=width, count=count):
                    self._drive(f"remake_{count}_{width}x{height}", width, height, mod, lan_state=state)

    def test_start_factions_real_window(self):
        self._drive("start_factions_1600x900", 1600, 900, lan_state="roster_factions")

    def test_dimmed_left_and_out_rows_real_windows(self):
        """Fixture seats: player 2 has left (durable departed), player 3 is out (--eawr-live-roster-out). Both dim."""
        for width, height in ((1600, 900), (2560, 1080)):
            with self.subTest(width=width):
                data = self._drive(f"dimmed_{width}x{height}", width, height,
                                   ("--eawr-live-roster-out", "3"), lan_state="roster_left")
                strip, panel = data["roster"]["strip_again"]["rect"], data["roster"]["panel"]["rect"]
                self.assertGreater(panel[2], strip[2])

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_ROOT"), "needs the installed mod library on the host")
    def test_raw_capture_runs(self):
        # The Remake chain's own Coruscant has one player slot and the m2 fixture is pinned to the stock map hash, so the one
        # mod picture is Republic at War (the sibling folder the hero tray test uses): a skirmish with two player slots.
        chain = str(pathlib.Path(os.environ["EAWR_REMAKE_MOD_ROOT"]).parent / "1129810972")
        self.assertTrue(pathlib.Path(chain).is_dir(), chain)
        with tempfile.TemporaryDirectory(prefix="mp-roster-raw-") as temporary:
            directory = pathlib.Path(temporary).resolve()
            layer_xml = directory / "revised" / "Data" / "XML"
            layer_xml.mkdir(parents=True)
            shutil.copyfile(pathlib.Path(LAYOUT_FILE) if LAYOUT_FILE else ROOT / "tools/revised_build_tray/RevisedMpRoster.xml",
                            layer_xml / "RevisedMpRoster.xml")
            settings = directory / "settings.txt"
            settings.write_text("\n".join(["eawr-settings 1", "revised_layer_enabled=1",
                                           "revised_layer_path=" + (directory / "revised").as_posix()]) + "\n", encoding="utf-8")
            for name, inputs in (("strip", ()), ("panel", ("--eawr-live-input", "f20:key:P"))):
                report, picture = self.shots / f"raw_{name}.json", self.shots / f"raw_{name}.png"
                result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--render-thread", "separate", "--resolution", "1280x720",
                                         "--path", str(ROOT / "apps/viewer/project"), "--",
                                         "--eawr-map", "data/art/maps/_mp_space_coruscant.ted", "--eawr-populate",
                                         "--eawr-live-session", "skirmish", "--eawr-live-ticks", "60", "--eawr-live-ai", "off",
                                         "--eawr-skirmish-slot", "1:Empire:0:human", "--eawr-skirmish-slot", "2:Rebel:1:ai",
                                         "--eawr-live-lan-test", LAN_STATE, "--eawr-mod-root", chain, *inputs,
                                         "--eawr-lighting", "sh", "--eawr-environment", "map",
                                         "--eawr-report", str(report), "--eawr-capture", str(picture),
                                         "--eawr-game-root", GAME_ROOT, "--eawr-audio", "off",
                                         "--eawr-settings-file", str(settings), "--eawr-save-dir", str(directory / "saves")],
                                        cwd=ROOT, capture_output=True, text=True, timeout=900)
                (self.shots / f"raw_{name}.log").write_text(result.stdout + result.stderr, encoding="utf-8")
                self.assertEqual(result.returncode, 0, (result.stdout + result.stderr)[-4000:])
                roster = json.loads(report.read_text(encoding="utf-8"))["hud"]["mp_roster"]
                print(f"raw {name}: {roster}", flush=True)
                self.assertTrue(roster["available"], roster)
                self.assertEqual(roster["shown"], name == "panel", roster)
                self.assertEqual(roster["panel"], name == "panel", roster)
                self.assertEqual(roster["rows"], 2 if name == "panel" else 0, roster)


if __name__ == "__main__":
    unittest.main()
