"""Two viewers play one LAN Galactic Conquest game and press F6 (#11344).

Quick save is never written in a multiplayer game (WGS-33). The box must say so and name the way to save, not an internal reason.
Each side's picture of the box is kept (quick-save-<role>.png).
"""
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_lan_lobby as lobby  # noqa: E402

# The rig's suite runner: these viewers are started by hand and write no viewer report (#9103).
RIG_HAND_STARTED_VIEWERS = True
EXPECTED = "Quick save is not available in a multiplayer game. To save, press Esc and choose Save Game."

DRIVER = '''extends SceneTree
var in_game_at = -1
var pressed_at = -1
var shown_at = -1
var done = false
func _initialize(): call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func caption():
    var modal = root.find_child("SaveModal", true, false)
    if modal == null or not modal.is_visible_in_tree(): return ""
    for node in modal.find_children("IDC_CAPTION", "", true, false):
        if node.is_visible_in_tree(): return str(node.get_meta("save_caption", ""))
    return ""
func _process(_delta):
    if FileAccess.file_exists(STOP):
        quit(0)
        return false
    var now = Time.get_ticks_msec()
    if root.find_child("GalacticWorldOverlays", true, false) == null or done: return false
    if in_game_at < 0: in_game_at = now
    if pressed_at < 0:
        if now - in_game_at < 15000: return false
        pressed_at = now
        for down in [true, false]:
            var event = InputEventKey.new()
            event.keycode = KEY_F6
            event.pressed = down
            Input.parse_input_event(event)
        return false
    var text = caption()
    if text == "" or text.begins_with("Saving"):
        shown_at = -1
        if now - pressed_at > 60000:
            done = true
            print("quick-save-rig no answer: " + text)
        return false
    if shown_at < 0: shown_at = now
    if now - shown_at < 2000: return false
    done = true
    root.get_texture().get_image().save_png(PICTURE)
    print("quick-save-rig box: " + text)
    return false
'''


@unittest.skipUnless(lobby.RUNTIME and lobby.GAME_ROOT, "requires GPU viewer and installed game")
class MultiplayerQuickSaveRuntime(unittest.TestCase):
    def test_f6_in_a_multiplayer_campaign_says_how_to_save(self):
        directory = Path(tempfile.mkdtemp(prefix="mp-quick-save-"))
        keep = Path(os.environ.get("EAWR_LAN_LOBBY_CAPTURE_DIR") or directory)
        keep.mkdir(parents=True, exist_ok=True)
        font_cache = directory / "fonts"
        extract = subprocess.run([sys.executable, str(lobby.TOOL), "--game-root", lobby.GAME_ROOT,
                                  "--out", str(font_cache), "--allow-unknown-build", "--json"],
                                 capture_output=True, text=True, timeout=120, check=False)
        self.assertEqual(extract.returncode, 0, extract.stdout + extract.stderr)
        port = None
        for _ in range(200):  # a port free for TCP and UDP together (the host listens on both)
            with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as tcp, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
                try:
                    tcp.bind(("0.0.0.0", 0))
                    udp.bind(("0.0.0.0", tcp.getsockname()[1]))
                    port = tcp.getsockname()[1]
                    break
                except OSError:
                    continue
        self.assertIsNotNone(port, "no port free for TCP and UDP")
        roles = ("host", "join1")
        stop = directory / "stop"
        processes, logs = {}, {}
        texts = {role: "" for role in roles}
        try:
            for role in roles:
                peer = directory / role
                (peer / "saves").mkdir(parents=True)
                driver = peer / "driver.gd"
                driver.write_text(DRIVER.replace("STOP", json.dumps(stop.as_posix()))
                                  .replace("PICTURE", json.dumps((keep / ("quick-save-" + role + ".png")).as_posix())), encoding="utf-8")
                command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720", "--max-fps", "30",
                           "--path", str(lobby.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                           "--eawr-game-root", lobby.GAME_ROOT, "--eawr-font-cache", str(font_cache),
                           "--eawr-skirmish-setup", "--eawr-lan-acceptance", "--eawr-gc-lan-acceptance", "auto",
                           "--eawr-gc-lan-peers", "2", "--eawr-gc-lan-final-tick", "1000000", "--eawr-gc-lan-out", str(peer),
                           "--eawr-galactic-save-dir", str(peer / "saves"), "--eawr-setup-profile", str(peer / "profile.cfg"),
                           "--eawr-settings-file", str(peer / "settings.cfg"), "--eawr-audio", "off",
                           *(("--eawr-lan-host", str(port)) if role == "host" else ("--eawr-lan-join", "127.0.0.1:" + str(port)))]
                logs[role] = (peer / "viewer.log").open("w", encoding="utf-8")
                processes[role] = subprocess.Popen(command, cwd=lobby.ROOT, stdin=subprocess.DEVNULL,
                                                   stdout=logs[role], stderr=subprocess.STDOUT, text=True)
                time.sleep(3)
            deadline = time.monotonic() + 900
            while time.monotonic() < deadline:
                texts = {role: (directory / role / "viewer.log").read_text(encoding="utf-8", errors="replace") for role in roles}
                if all("quick-save-rig " in text for text in texts.values()):
                    break
                for role, process in processes.items():
                    if process.poll() is not None:
                        self.fail(role + " exited early (code " + str(process.returncode) + "):\n" + texts[role][-6000:])
                time.sleep(2)
            for role in roles:
                self.assertIn("quick-save-rig box: " + EXPECTED, texts[role], role + ":\n" + texts[role][-6000:])
                self.assertTrue((keep / ("quick-save-" + role + ".png")).is_file(), role)
                self.assertEqual(list((directory / role / "saves").glob("Quick Save*")), [], "no quick save is written")
        finally:
            stop.touch()
            for process in processes.values():
                try:
                    process.wait(timeout=60)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=20)
            for log in logs.values():
                log.close()


if __name__ == "__main__":
    unittest.main()
