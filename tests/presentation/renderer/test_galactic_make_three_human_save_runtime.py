"""Three real viewers play one vanilla Galactic Conquest LAN game until the first pre-battle autosave exists (#8890 fixture maker).

Rig only. The save is a private, same-build fixture for test_galactic_load_fewer_humans_runtime.py: it is written as base64
text (the rig copies back text files only) under the run's output folder and is never committed. Enable with
EAWR_JOB_MAKE_THREE=1 next to the rig's EAWR_GODOT_VIEWER_RUNTIME_TEST, EAWR_GODOT_EXECUTABLE and EAWR_EAW_GAME_ROOT.
"""
import base64
import hashlib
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

DRIVER = '''extends SceneTree
var join_seen_wall = -1.0
var answered = false
func _initialize(): call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func _process(_delta):
    if FileAccess.file_exists(STOP):
        quit(0)
        return false
    var wall = Time.get_unix_time_from_system()
    for node in root.find_children("*", "Button", true, false):
        if node.is_visible_in_tree() and node.text == "OK":
            node.emit_signal("pressed")
            break
    var summary = root.find_child("galactic_story_summary", true, false)
    if summary != null and summary.is_visible_in_tree():
        var close_button = summary.find_child("IDC_SUMMARY_DIALOG_CLOSE_BUTTON", true, false)
        if close_button != null: close_button.emit_signal("pressed")
    var joins = []
    for node in root.find_children("*", "BaseButton", true, false):
        if node.is_visible_in_tree() and node.has_meta("battle_caption") and str(node.get_meta("battle_caption")).begins_with("Join"):
            joins.append(node)
    if joins.size() > 0:
        if join_seen_wall < 0.0: join_seen_wall = wall
        if not answered and wall - join_seen_wall > 12.0 and not joins[0].disabled:
            answered = true
            joins[0].emit_signal("pressed")
    return false
'''


@unittest.skipUnless(lobby.RUNTIME and lobby.GAME_ROOT and os.environ.get("EAWR_JOB_MAKE_THREE"),
                     "rig-only fixture maker: set EAWR_JOB_MAKE_THREE=1 with the rig's viewer runtime environment")
class MakeThreeHumanSave(unittest.TestCase):
    def test_three_viewers_write_a_same_build_three_human_save(self):
        directory = Path(tempfile.mkdtemp(prefix="make-three-"))
        keep = Path(os.environ.get("EAWR_LAN_LOBBY_CAPTURE_DIR") or directory)
        keep.mkdir(parents=True, exist_ok=True)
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
        peers = int(os.environ.get("EAWR_MAKE_PEERS", "3"))  # 2 makes the control save of the fewer-humans run
        roles = ("host", "join1", "join2")[:peers]
        stop = directory / "stop"
        processes, logs = {}, {}
        try:
            for role in roles:
                peer = directory / role
                (peer / "saves").mkdir(parents=True)
                driver = peer / "driver.gd"
                driver.write_text(DRIVER.replace("STOP", json.dumps(str(stop))), encoding="utf-8")
                command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720", "--max-fps", "30",
                           "--path", str(lobby.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                           "--eawr-game-root", lobby.GAME_ROOT, "--eawr-font-cache", str(font_cache),
                           "--eawr-skirmish-setup", "--eawr-lan-acceptance", "--eawr-gc-lan-acceptance", "auto",
                           "--eawr-gc-lan-peers", str(peers), "--eawr-gc-lan-final-tick", "1000000", "--eawr-gc-lan-out", str(peer),
                           "--eawr-galactic-save-dir", str(peer / "saves"), "--eawr-setup-profile", str(peer / "profile.cfg"),
                           "--eawr-settings-file", str(peer / "settings.cfg"), "--eawr-audio", "off"]
                command += (["--eawr-lan-host", str(port)] if role == "host" else ["--eawr-lan-join", "127.0.0.1:" + str(port)])
                logs[role] = (peer / "viewer.log").open("w", encoding="utf-8")
                processes[role] = subprocess.Popen(command, cwd=lobby.ROOT, stdin=subprocess.DEVNULL,
                                                   stdout=logs[role], stderr=subprocess.STDOUT, text=True)
                time.sleep(3)
            deadline = time.monotonic() + 1500
            while time.monotonic() < deadline:
                if all(list((directory / r / "saves").glob("*.eawrsave")) for r in roles):
                    time.sleep(20)  # the autosaves are complete files by now
                    break
                if all(p.poll() is not None for p in processes.values()):
                    break
                time.sleep(5)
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
        exported = {}
        for role in roles:
            for save in sorted((directory / role / "saves").glob("*.eawrsave")):
                data = save.read_bytes()
                target = keep / (role + "__" + save.stem.replace(" ", "_") + ".eawrsave.b64.txt")
                target.write_text(base64.b64encode(data).decode("ascii"), encoding="ascii")
                exported.setdefault(role, []).append([save.name, len(data), hashlib.sha256(data).hexdigest()])
        (keep / "make-summary.json").write_text(json.dumps(exported, indent=2) + "\n", encoding="utf-8")
        self.assertTrue(exported.get("host"), exported)


if __name__ == "__main__":
    unittest.main()
