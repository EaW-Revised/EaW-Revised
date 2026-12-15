"""The galaxy Players list on the command-bar route, in a real LAN Galactic Conquest match (docs/ui/mp-match-hud.md, GLR-10).

Two real viewers, a host and a guest, start a Galactic Conquest game through the lobby launch the acceptance rig uses, in an
interactive window of 1600x900 (16:9) and of 1680x720 (21:9) with the shipped RevisedMpRoster.xml mounted as a Revised layer.
Each peer's driver presses the mapped Player List key until the list shows, reads what is on screen (the board's rectangle, its
rows, the faction icons, the client size) and saves the root viewport (the pictures of the real window), presses the key again
and saves the closed galaxy. The case checks that every admitted seat is a row of the list on both peers, that it sits inside the
safe area under the leader portrait buttons, that the pointer never lands on it, and that both peers stayed in sync.

    pwsh tools/rig/Invoke-RigSuite.ps1 -Suite tests/presentation/renderer/test_viewer_galactic_players_list_lan_runtime.py -ViewerArtifact <viewer-artifact.json>

EAWR_PLAYERS_LIST_OUT names the folder the pictures and traces are copied to.
"""
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

from tests.presentation.renderer import test_viewer_galactic_build_tray_lan_runtime as tray
from tests.presentation.renderer import test_viewer_galactic_command_bar_runtime as support

ROOT, RUNTIME, GAME_ROOT = support.ROOT, support.RUNTIME, support.GAME_ROOT
CAMPAIGN = tray.CAMPAIGN
SIZES = ((1600, 900), (1680, 720))
FINAL_TICK = os.environ.get("EAWR_PLAYERS_LIST_FINAL_TICK", "4500")

DRIVER = '''extends SceneTree
var OUT = %(out)s
var elapsed = 0.0
var phase = 0
var wait_until = 0.0
var tries = 0
var trace = {"samples": {}}
func _initialize(): call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func press_p():
    for down in [true, false]:
        var event = InputEventKey.new()
        event.keycode = KEY_P
        event.physical_keycode = KEY_P
        event.pressed = down
        Input.parse_input_event(event)
func sample():
    var board = root.find_child("EawrMpRoster", true, false)
    var info = {"visible": board != null and board.is_visible_in_tree(), "rows": [], "icons": 0}
    if board != null:
        info["rect"] = [board.position.x, board.position.y, board.size.x, board.size.y]
        info["filter"] = board.mouse_filter
        for node in board.get_children():
            if node.has_meta("eawr_roster_player") and node.is_visible_in_tree():
                var named = str(node.name).begins_with("EawrMpRosterFactionIcon")
                info["rows"].append({"player": int(node.get_meta("eawr_roster_player")), "faction": str(node.get_meta("eawr_roster_faction")),
                    "icon": named})
                if named: info["icons"] += 1
    return info
func shot(name):
    var image = root.get_viewport().get_texture().get_image()
    image.save_png(OUT + "/" + name + ".png")
func finish(error):
    trace["error"] = error
    trace["client_size"] = [root.size.x, root.size.y]
    trace["viewport_size"] = [root.get_visible_rect().size.x, root.get_visible_rect().size.y]
    var out = FileAccess.open(OUT + "/trace.json", FileAccess.WRITE)
    out.store_string(JSON.stringify(trace))
    out.close()
func _process(delta):
    elapsed += delta
    for node in root.find_children("*", "Button", true, false):
        if node.is_visible_in_tree() and node.text == "OK":
            node.emit_signal("pressed")
            break
    var summary = root.find_child("galactic_story_summary", true, false)
    if summary != null and summary.is_visible_in_tree():
        var close_button = summary.find_child("IDC_SUMMARY_DIALOG_CLOSE_BUTTON", true, false)
        if close_button != null: close_button.emit_signal("pressed")
    if phase >= 5 or elapsed < wait_until: return false
    if root.find_child("CampaignSpaceBattleReady", true, false) != null and phase < 5:
        finish("a battle opened before the list was observed")
        phase = 5
        return false
    if phase == 0:
        # The list exists only once the match HUD has run a frame; a key press before that is dropped, so press until it shows.
        if elapsed < 20.0: return false
        var seen = sample()
        if seen["visible"] and not seen["rows"].is_empty():
            trace["samples"]["open"] = seen
            wait_until = elapsed + 2.0
            phase = 1
        elif tries < 60:
            tries += 1
            press_p()
            wait_until = elapsed + 2.0
        else:
            finish("the list never showed")
            phase = 5
    elif phase == 1:
        trace["samples"]["open"] = sample()
        shot("open")
        press_p()
        wait_until = elapsed + 2.0
        phase = 2
    elif phase == 2:
        trace["samples"]["closed"] = sample()
        shot("closed")
        press_p()
        wait_until = elapsed + 2.0
        phase = 3
    elif phase == 3:
        trace["samples"]["reopened"] = sample()
        shot("reopened")
        finish("")
        phase = 5
    return false
'''


def settings_file(directory, layer, size):
    path = directory / "settings.cfg"
    # A player run applies the saved window, and without these keys the file defaults to full screen on the rig display.
    path.write_text("\n".join(["eawr-settings 1", "video.windowed=1", "video.window_width=%d" % size[0],
                               "video.window_height=%d" % size[1], "revised_layer_enabled=1",
                               "revised_layer_path=" + layer.as_posix()]) + "\n", encoding="utf-8")
    return path


@unittest.skipUnless(RUNTIME and GAME_ROOT and os.environ.get("EAWR_GODOT_EXECUTABLE"),
                     "requires the GPU viewer and installed FoC")
class GalacticPlayersListLan(unittest.TestCase):
    def run_pair(self, size):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-players-list-"))
        layer = directory / "revised"
        (layer / "Data/XML").mkdir(parents=True)
        shutil.copyfile(ROOT / "tools/revised_build_tray/RevisedMpRoster.xml", layer / "Data/XML/RevisedMpRoster.xml")
        settings = settings_file(directory, layer, size)
        font_cache = directory / "fonts"
        extract = subprocess.run([sys.executable, str(tray.TOOL), "--game-root", GAME_ROOT, "--out", str(font_cache),
                                  "--allow-unknown-build", "--json"], capture_output=True, text=True, timeout=120, check=False)
        self.assertEqual(extract.returncode, 0, extract.stdout + extract.stderr)
        port = tray.free_ports(1)[0]
        processes, logs, peers = {}, {}, {}
        try:
            for role in ("host", "join"):
                peer = directory / role
                (peer / "saves").mkdir(parents=True)
                peers[role] = peer
                driver = peer / "driver.gd"
                driver.write_text(DRIVER % {"out": json.dumps(peer.as_posix())}, encoding="utf-8")
                arguments = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "%dx%d" % size, "--max-fps", "30",
                             "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                             "--eawr-game-root", GAME_ROOT, "--eawr-font-cache", str(font_cache),
                             "--eawr-skirmish-setup", "--eawr-lan-acceptance", "--eawr-gc-lan-acceptance", CAMPAIGN,
                             "--eawr-gc-lan-final-tick", FINAL_TICK, "--eawr-gc-lan-out", str(peer),
                             "--eawr-lan-input-delay", "3", "--eawr-galactic-save-dir", str(peer / "saves"),
                             "--eawr-setup-profile", str(peer / "profile.cfg"),
                             "--eawr-settings-file", str(settings)]
                arguments += (["--eawr-lan-host", str(port)] if role == "host" else ["--eawr-lan-join", "127.0.0.1:" + str(port)])
                env = dict(os.environ, APPDATA=str(peer / "appdata"), LOCALAPPDATA=str(peer / "localappdata"))
                (peer / "appdata").mkdir()
                (peer / "localappdata").mkdir()
                logs[role] = (peer / "viewer.log").open("w", encoding="utf-8")
                processes[role] = subprocess.Popen(arguments, cwd=ROOT, stdout=logs[role], stderr=subprocess.STDOUT, env=env)
            deadline = time.monotonic() + 900
            codes = {}
            for role, process in processes.items():
                try:
                    codes[role] = process.wait(timeout=max(1.0, deadline - time.monotonic()))
                except subprocess.TimeoutExpired:
                    codes[role] = None
        finally:
            for process in processes.values():
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=10)
            for log in logs.values():
                log.close()
        out = pathlib.Path(os.environ.get("EAWR_PLAYERS_LIST_OUT") or ROOT / "out" / "players-list-lan")
        out.mkdir(parents=True, exist_ok=True)
        label = "%dx%d" % size
        for role, peer in peers.items():
            for name in ("open.png", "closed.png", "reopened.png", "trace.json", "viewer.log"):
                if (peer / name).is_file():
                    shutil.copyfile(peer / name, out / ("%s-%s-%s" % (label, role, name)))
        for role, peer in peers.items():
            tail = (peer / "viewer.log").read_text(encoding="utf-8", errors="replace")[-6000:]
            self.assertEqual(codes[role], 0, (role, tail))
        return peers

    def check_size(self, size):
        peers = self.run_pair(size)
        receipts = {role: json.loads((peer / "gc.json").read_text(encoding="utf-8")) for role, peer in peers.items()}
        self.assertTrue(all(not item["desync"] for item in receipts.values()), receipts)
        self.assertEqual(receipts["host"]["final_state_sha256"], receipts["join"]["final_state_sha256"])
        for role, peer in peers.items():
            trace = json.loads((peer / "trace.json").read_text(encoding="utf-8"))
            self.assertEqual(trace["error"], "", (role, trace))
            print("client size", size, role, trace["client_size"], trace["viewport_size"])
            expected = [row for row in receipts[role]["roster"] if row["player"] != 0]
            opened = trace["samples"]["open"]
            self.assertTrue(opened["visible"], (role, trace))
            self.assertEqual(sorted({row["player"] for row in opened["rows"]}), sorted({row["player"] for row in expected}),
                             (role, "every admitted seat is a row", opened))
            self.assertGreater(opened["icons"], 0, (role, "the faction icons come from the mounted faction data", opened))
            x, y, width, height = opened["rect"]
            viewport = trace["viewport_size"]
            self.assertTrue(x >= 0 and y >= 0 and x + width <= viewport[0] and y + height <= viewport[1], (role, "inside the window", opened, viewport))
            self.assertGreater(y, 0.05 * viewport[1], (role, "below the leader portrait buttons", opened))
            self.assertEqual(opened["filter"], 2, (role, "the list takes no pointer event (MOUSE_FILTER_IGNORE)", opened))
            self.assertFalse(trace["samples"]["closed"]["visible"], (role, trace["samples"]["closed"]))
            self.assertEqual(trace["samples"]["reopened"]["rows"], opened["rows"], (role, "closing and reopening shows the same rows"))

    def test_players_list_16x9(self):
        self.check_size(SIZES[0])

    def test_players_list_21x9(self):
        self.check_size(SIZES[1])


if __name__ == "__main__":
    unittest.main()
