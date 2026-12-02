"""Two viewers reload a saved multiplayer campaign in the GC acceptance mode and launch it (#9091, #8890 state 4).

The rig supplies a private same-build save through EAWR_JOB_RELOAD_SAVE (an -ExtraArtifact mapping plus
-Env 'EAWR_JOB_RELOAD_SAVE={artifact:...}'); the save is never committed and the test skips without it. The host runs with
--eawr-gc-lan-load (the product Load Game steps, then the room's own Start); with a 3-human save and two viewers one saved
human seat is vacant and the computer plays it. The test keeps a picture of each running game.
"""
import json
import os
from pathlib import Path
import shutil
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

DRIVER = '''extends SceneTree
var in_game_at = -1
var shot_taken = false
func _initialize(): call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func _process(_delta):
    if FileAccess.file_exists(STOP):
        quit(0)
        return false
    for node in root.find_children("*", "Button", true, false):
        if node.is_visible_in_tree() and node.text == "OK":
            node.emit_signal("pressed")
            break
    if root.find_child("GalacticWorldOverlays", true, false) != null:
        if in_game_at < 0:
            in_game_at = Time.get_ticks_msec()
            print("reload-rig in game")
        elif not shot_taken and Time.get_ticks_msec() - in_game_at > 20000:
            shot_taken = true
            root.get_texture().get_image().save_png(IN_GAME)
            print("reload-rig in game picture taken")
    return false
'''


@unittest.skipUnless(lobby.RUNTIME and lobby.GAME_ROOT and os.environ.get("EAWR_JOB_RELOAD_SAVE"),
                     "requires GPU viewer, installed game and a private same-build multiplayer save artifact")
class ReloadAcceptanceRuntime(unittest.TestCase):
    def test_two_viewers_reload_a_saved_campaign_and_it_launches(self):
        directory = Path(tempfile.mkdtemp(prefix="reload-acceptance-"))
        keep = Path(os.environ.get("EAWR_LAN_LOBBY_CAPTURE_DIR") or directory)
        keep.mkdir(parents=True, exist_ok=True)
        save = directory / "reload.eawrsave"
        shutil.copyfile(os.environ["EAWR_JOB_RELOAD_SAVE"], save)
        font_cache = directory / "fonts"
        extract = subprocess.run([sys.executable, str(lobby.TOOL), "--game-root", lobby.GAME_ROOT,
                                  "--out", str(font_cache), "--allow-unknown-build", "--json"],
                                 capture_output=True, text=True, timeout=120, check=False)
        self.assertEqual(extract.returncode, 0, extract.stdout + extract.stderr)
        port = None
        for _ in range(200):  # a port free for TCP and UDP together (the host listens on both)
            tcp = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                tcp.bind(("0.0.0.0", 0))
                candidate = tcp.getsockname()[1]
                udp.bind(("0.0.0.0", candidate))
                port = candidate
                break
            except OSError:
                continue
            finally:
                tcp.close()
                udp.close()
        self.assertIsNotNone(port, "no port free for TCP and UDP")
        roles = ("host", "join1")
        stop = directory / "stop"
        processes, logs = {}, {}
        try:
            for role in roles:
                peer = directory / role
                (peer / "saves").mkdir(parents=True)
                driver = peer / "driver.gd"
                driver.write_text(DRIVER.replace("STOP", json.dumps(str(stop)))
                                  .replace("IN_GAME", json.dumps(str(keep / ("reload-4-in-game-" + role + ".png")))),
                                  encoding="utf-8")
                command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720", "--max-fps", "30",
                           "--path", str(lobby.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                           "--eawr-game-root", lobby.GAME_ROOT, "--eawr-font-cache", str(font_cache),
                           "--eawr-skirmish-setup", "--eawr-lan-acceptance", "--eawr-gc-lan-acceptance", "auto",
                           "--eawr-gc-lan-peers", "2", "--eawr-gc-lan-final-tick", "1000000", "--eawr-gc-lan-out", str(peer),
                           "--eawr-galactic-save-dir", str(peer / "saves"), "--eawr-setup-profile", str(peer / "profile.cfg"),
                           "--eawr-settings-file", str(peer / "settings.cfg"), "--eawr-audio", "off"]
                if role == "host":
                    command += ["--eawr-gc-lan-load", str(save), "--eawr-lan-host", str(port)]
                else:
                    command += ["--eawr-lan-join", "127.0.0.1:" + str(port)]
                logs[role] = (peer / "viewer.log").open("w", encoding="utf-8")
                processes[role] = subprocess.Popen(command, cwd=lobby.ROOT, stdin=subprocess.DEVNULL,
                                                   stdout=logs[role], stderr=subprocess.STDOUT, text=True)
                time.sleep(3)
            deadline = time.monotonic() + 1200
            texts = {role: "" for role in roles}
            while time.monotonic() < deadline:
                texts = {role: (directory / role / "viewer.log").read_text(encoding="utf-8", errors="replace") for role in roles}
                self.assertNotIn("EAWR GC acceptance setup failed", texts["host"] + texts["join1"], texts["host"][-4000:])
                if all("reload-rig in game picture taken" in text for text in texts.values()):
                    break
                for role, process in processes.items():
                    if process.poll() is not None:
                        self.fail(role + " exited early (code " + str(process.returncode) + "):\n" + texts[role][-6000:])
                time.sleep(2)
            self.assertIn("EAWR GC acceptance reload: restore selected", texts["host"], texts["host"][-6000:])
            for role in roles:
                self.assertIn("reload-rig in game picture taken", texts[role], role + ":\n" + texts[role][-6000:])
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
            for role in roles:
                shutil.copyfile(directory / role / "viewer.log", keep / ("reload-" + role + "-viewer.log"))


if __name__ == "__main__":
    unittest.main()
