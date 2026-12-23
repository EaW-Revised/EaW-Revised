"""Two viewers load a saved multiplayer campaign that has THREE human seats (#8890).

The rig supplies the private 3-human save through EAWR_JOB_FEWER_CHECKPOINT (an -ExtraArtifact mapping plus
-Env 'EAWR_JOB_FEWER_CHECKPOINT={artifact:...}'); the save is never committed and the test skips without it.
Two players are in the room, so the computer takes the third saved human seat. The test keeps four pictures per run,
one per state: no save picked, the save picked with two of three humans, Start pressed (restoring) and in the game.
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_lan_lobby as lobby  # noqa: E402

DRIVER = '''extends SceneTree
var applied = false
var in_game_at = -1
var shot_taken = false
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func _process(_delta):
    for node in root.find_children("*", "Button", true, false):
        if node.is_visible_in_tree() and node.text == "OK":
            node.emit_signal("pressed")
            break
    if FileAccess.file_exists(STOP):
        quit(0)
        return false
    if root.find_child("GalacticWorldOverlays", true, false) != null:
        if in_game_at < 0:
            in_game_at = Time.get_ticks_msec()
            print("fewer-rig in game")
        elif not shot_taken and Time.get_ticks_msec() - in_game_at > 20000:
            shot_taken = true
            root.get_texture().get_image().save_png(IN_GAME)
            print("fewer-rig in game picture taken")
        return false
    if HOST and not applied:
        for node in root.find_children("*", "", true, false):
            if node is BaseButton and node.is_visible_in_tree() and not node.disabled:
                # The checkpoint panel holds its summary, the saved-seat combos (one per peer, in CheckpointSeatScroll), and Apply.
                var seat_combos = 0
                var summaries = 0
                for sibling in node.get_parent().get_children():
                    seat_combos += int(sibling.get_class() == "EawrUiCombo")
                    if sibling.name == "CheckpointSeatScroll":  # #11138: the seat combos scroll inside this container
                        for row in sibling.get_child(0).get_children():
                            seat_combos += int(row.get_class() == "EawrUiCombo")
                    summaries += int(sibling.name == "CheckpointSummary")
                if node.get_class() == "EawrUiButton" and seat_combos == COMBOS and summaries == 1:
                    applied = true
                    node.emit_signal("pressed")
                    print("fewer-rig applied saved seats")
                    break
    return false
'''


@unittest.skipUnless(lobby.RUNTIME and lobby.GAME_ROOT and os.environ.get("EAWR_JOB_FEWER_CHECKPOINT"),
                     "requires GPU viewer, installed game and a private 3-human multiplayer checkpoint artifact")
class LoadFewerHumansRuntime(unittest.TestCase):
    def test_two_players_load_a_three_human_save_and_the_ai_takes_the_third_seat(self):
        directory = Path(tempfile.mkdtemp(prefix="fewer-humans-"))
        keep = Path(os.environ.get("EAWR_LAN_LOBBY_CAPTURE_DIR") or directory)
        keep.mkdir(parents=True, exist_ok=True)
        saves = directory / "saves"
        saves.mkdir()
        save = Path(os.environ["EAWR_JOB_FEWER_CHECKPOINT"])
        self.assertTrue(save.is_file())
        shutil.copyfile(save, saves / "Fewer.eawrsave")
        font_cache = directory / "fonts"
        extract = subprocess.run([sys.executable, str(lobby.TOOL), "--game-root", lobby.GAME_ROOT,
                                  "--out", str(font_cache), "--allow-unknown-build", "--json"],
                                 capture_output=True, text=True, timeout=120, check=False)
        self.assertEqual(extract.returncode, 0, extract.stdout + extract.stderr)
        # A control save ("control" in its file name) is loaded by ALL its three humans: nothing is vacant.
        full = "control3" in save.name
        roles = ["host", "guest"] + (["guest2"] if full else [])
        ports = dict(zip(roles, lobby.free_udp_ports(len(roles))))
        game = "Fewer humans rig"
        # Every "sleep:N" is N rendered frames (about 30 per second): the restore of the save takes real time, so the waits are long.
        scripts = {
            "host": ["host_options", "host_dropdown:game_type=TEXT_GAME_TYPE_CAMPAIGN", "host:" + game,
                     "wait:room_player:Fewer guest@180", *(["wait:room_player:Fewer guest2@180"] if full else []), "wait:content_ready@180", "sleep:90", "snapshot",
                     "shot:fewer-1-no-save-picked", "load_game", "wait:load_list@180", "sleep:300", "click_row:0", "sleep:150",
                     "click:load:IDC_LOAD_GAME_BUTTON", "wait:load_list_closed@60", "sleep:900", "snapshot",
                     "shot:fewer-2-save-picked-two-of-three", "sleep:3600", "ready", "sleep:1800", "start", "sleep:30", "snapshot",
                     "shot:fewer-3-start-pressed", "sleep:9000"],
            "guest": ["wait:game:" + game + "@180", "join:" + game, "wait:room_player:Fewer guest@180", "sleep:5700",
                      "ready", "sleep:12000"],  # in a room a guest's Ready is its accept
        }
        scripts["guest2"] = scripts["guest"]
        stop = directory / "stop"
        processes, logs = {}, {}
        try:
            for role in roles:
                port = ports[role]
                settings = directory / (role + "-settings.cfg")
                settings.write_text("eawr-settings 1\nvideo.vsync=0\n", encoding="utf-8")
                driver = directory / (role + "-driver.gd")
                driver.write_text(DRIVER.replace("STOP", json.dumps(str(stop)))
                                  .replace("IN_GAME", json.dumps(str(keep / ("fewer-4-in-game-" + role + ".png"))))
                                  .replace("COMBOS", str(len(roles))).replace("HOST", "true" if role == "host" else "false"), encoding="utf-8")
                actions = [item for step in scripts[role] for item in ("--eawr-lan-do", step)]
                command = lobby.command(font_cache, role, keep, keep / (role + "-final.png"),
                                        "--eawr-lan-name", "Fewer " + role,
                                        "--eawr-lan-broadcast-port", str(port),
                                        *[arg for name, other in ports.items() if name != role for arg in ("--eawr-lan-broadcast-extra", str(other))],
                                        "--eawr-lan-game-port", "0",
                                        "--eawr-settings-file", str(settings),
                                        "--eawr-save-dir", str(saves), *actions,
                                        engine=("--script", str(driver), "--log-file", str(directory / (role + "-engine.log"))))
                logs[role] = (directory / (role + ".log")).open("w", encoding="utf-8")
                processes[role] = subprocess.Popen(command, cwd=lobby.ROOT, stdout=logs[role],
                                                   stderr=subprocess.STDOUT, text=True)
            deadline = time.monotonic() + 1500
            host_text = guest_text = ""
            while time.monotonic() < deadline:
                host_text = (directory / "host.log").read_text(encoding="utf-8", errors="replace")
                guest_text = (directory / "guest.log").read_text(encoding="utf-8", errors="replace")
                guest_texts = [(directory / (name + ".log")).read_text(encoding="utf-8", errors="replace") for name in roles[1:]]
                self.assertNotIn("saved seats refused", host_text, host_text[-6000:])
                if "fewer-rig in game picture taken" in host_text and "fewer-rig in game picture taken" in guest_text:
                    break
                for role, process in processes.items():
                    if process.poll() not in (None, 0):
                        self.fail(role + " exited early:\n" + (host_text if role == "host" else guest_text)[-6000:])
                time.sleep(0.5)
            if "control" not in save.name:  # a control save (2 humans, 2 players) has no missing human
                self.assertIn("Humans present 2 of 3", host_text, "the lobby names the missing human and the AI takeover")
            self.assertIn("saved seats accepted", host_text)
            self.assertIn("fewer-rig in game picture taken", host_text, host_text[-6000:])
            self.assertIn("fewer-rig in game picture taken", guest_text, guest_text[-6000:])
            for name in ("fewer-1-no-save-picked", "fewer-2-save-picked-two-of-three", "fewer-3-start-pressed"):
                self.assertTrue(any(keep.glob(name + "*.png")), name + " was not captured")
            stop.touch()
            for role, process in processes.items():
                try:
                    process.wait(timeout=60)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=10)
        finally:
            stop.touch()
            for process in processes.values():
                if process.poll() is None:
                    process.kill()
            for log in logs.values():
                log.close()


if __name__ == "__main__":
    unittest.main()
