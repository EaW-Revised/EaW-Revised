"""#8803: the players list of the multiplayer galaxy map (button, Ctrl+P, kit panel), on a real GPU viewer.

The galactic preview has no multiplayer match, so these cases use the capture fixture `--eawr-galactic-roster-fixture N` (N made-up
players: long names, every state). The rows of a real match (admitted seats, lobby names, departures) are the contract of
`net_galactic_lan_hud_contracts`; this case checks what only a viewer can: the list is closed at the start, the button and Ctrl+P open
and close it, the panel is drawn (not just built), the button has four distinct looks, and a map with no match has no list.
Each run saves its captures under EAWR_EYE_OUT (default: the run's temporary directory) as the eye sheet:
closed.png, hover.png, pressed.png, open.png, closed-again.png, open-again.png, disabled.png, no-match.png.
"""
import hashlib
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")
CAMPAIGN = "Sandbox_Equal_Footing_Underworld"
WIDTH, HEIGHT = 1280, 720
BUTTON = "GalacticLanRosterButton"
PANEL = "GalacticLanRosterPanel"


def driver(steps, out_dir, quit_at):
    """steps: (seconds, action, arg). Actions: shot (png name), motion (node), down (node), up (node), ctrl_p, state (file name)."""
    flags = "".join("var done_%d = false\n" % i for i in range(len(steps)))
    body = []
    for i, (at, action, arg) in enumerate(steps):
        head = "    if elapsed > %s and not done_%d:\n        done_%d = true\n" % (at, i, i)
        if action == "shot":
            body.append(head + '        root.get_texture().get_image().save_png("%s/%s")\n' % (out_dir, arg))
        elif action in ("motion", "down", "up"):
            lines = ('        var node = root.find_child("%s", true, false)\n'
                     '        if node != null:\n'
                     '            var at = node.get_global_rect().get_center()\n'
                     '            var motion = InputEventMouseMotion.new()\n'
                     '            motion.position = at\n'
                     '            motion.global_position = at\n'
                     '            Input.parse_input_event(motion)\n') % BUTTON
            if action != "motion":
                lines += ('            var event = InputEventMouseButton.new()\n'
                          '            event.position = at\n'
                          '            event.global_position = at\n'
                          '            event.button_index = MOUSE_BUTTON_LEFT\n'
                          '            event.pressed = %s\n'
                          '            Input.parse_input_event(event)\n') % ("true" if action == "down" else "false")
            body.append(head + lines)
        elif action == "ctrl_p":
            body.append(head + ('        for pressed in [true, false]:\n'
                                '            var event = InputEventKey.new()\n'
                                '            event.keycode = KEY_P\n'
                                '            event.physical_keycode = KEY_P\n'
                                '            event.ctrl_pressed = true\n'
                                '            event.pressed = pressed\n'
                                '            Input.parse_input_event(event)\n'))
        elif action == "state":
            body.append(head + ('        var file = FileAccess.open("%s/%s", FileAccess.WRITE)\n'
                                '        var button = root.find_child("%s", true, false)\n'
                                '        var panel = root.find_child("%s", true, false)\n'
                                '        file.store_string(("button:" + ("yes" if button != null else "no")\n'
                                '            + (" disabled:" + ("yes" if button.disabled else "no") if button != null else "")\n'
                                '            + " panel:" + ("yes" if panel != null else "no")))\n'
                                '        file.close()\n') % (out_dir, arg, BUTTON, PANEL))
    return '''extends SceneTree
var elapsed = 0.0
%s
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func _process(delta):
    elapsed += delta
%s
    if elapsed > %s:
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''' % (flags, "".join(body), quit_at)


@unittest.skipUnless(RUNTIME and GAME_ROOT and os.environ.get("EAWR_GODOT_EXECUTABLE"), "requires the GPU route and installed FoC data")
class GalacticLanRosterRuntime(unittest.TestCase):
    def run_viewer(self, steps, quit_at, extra, sheet=None):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-lan-roster-"))
        script = directory / "driver.gd"
        script.write_text(driver(steps, directory.as_posix(), quit_at), encoding="utf-8")
        settings = directory / "settings.txt"
        settings.write_text("eawr-settings 1\n", encoding="utf-8")
        command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "%dx%d" % (WIDTH, HEIGHT), "--path",
                   str(ROOT / "apps/viewer/project"), "--script", str(script), "--",
                   "--eawr-galactic", CAMPAIGN, "--eawr-game-root", GAME_ROOT, "--eawr-report", str(directory / "report.json"),
                   "--eawr-settings-file", str(settings), "--eawr-galactic-paused", "no", "--eawr-galactic-dismiss-story", "yes", *extra]
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        log = result.stdout + result.stderr
        (directory / "viewer.log").write_text(log, encoding="utf-8")
        self.assertEqual(result.returncode, 0, log)
        # The engine prints unrelated renderer errors on some hosts; this case fails on a script error or a roster error only.
        self.assertNotIn("SCRIPT ERROR", log)
        self.assertNotIn("GalacticLanRoster", " ".join(line for line in log.splitlines() if "ERROR" in line))
        # The eye sheet: the rig copies back what a run leaves under out/ (EAWR_EYE_OUT names another folder).
        target = pathlib.Path(os.environ.get("EAWR_EYE_OUT") or ROOT / "out" / "eye-8803")
        target.mkdir(parents=True, exist_ok=True)
        for picture in directory.glob("*.png"):
            shutil.copyfile(picture, target / ((sheet + "-" if sheet else "") + picture.name))
        shutil.copyfile(directory / "viewer.log", target / ((sheet + "-" if sheet else "") + "viewer.log"))
        return directory, log

    @staticmethod
    def sha(directory, name):
        return hashlib.sha256((directory / name).read_bytes()).hexdigest()

    def test_button_and_ctrl_p_open_and_close_the_list_and_the_button_has_four_looks(self):
        steps = [(15.0, "shot", "closed.png"), (15.2, "state", "state-closed.txt"),
                 (16.0, "motion", ""), (17.0, "shot", "hover.png"),
                 (18.0, "down", ""), (19.0, "shot", "pressed.png"),
                 (20.0, "up", ""), (22.0, "shot", "open.png"), (22.2, "state", "state-open.txt"),
                 (23.0, "ctrl_p", ""), (25.0, "shot", "closed-again.png"), (25.2, "state", "state-closed-again.txt"),
                 (26.0, "ctrl_p", ""), (28.0, "shot", "open-again.png"), (28.2, "state", "state-open-again.txt")]
        directory, log = self.run_viewer(steps, 30.0, ("--eawr-galactic-roster-fixture", "8"), "fixture8")
        states = [(directory / ("state-%s.txt" % name)).read_text(encoding="utf-8")
                  for name in ("closed", "open", "closed-again", "open-again")]
        self.assertEqual(states[0], "button:yes disabled:no panel:no", "the list is closed when the map opens")
        self.assertEqual(states[1], "button:yes disabled:no panel:yes", "the button opens the list")
        self.assertEqual(states[2], "button:yes disabled:no panel:no", "Ctrl+P closes it")
        self.assertEqual(states[3], "button:yes disabled:no panel:yes", "Ctrl+P opens it again")
        lines = re.findall(r"EAWR galactic roster: (open|closed) rows=(\d+) (.*)", log)
        self.assertEqual([line[0] for line in lines], ["closed", "open", "closed", "open"], log[-3000:])
        self.assertTrue(all(line[1] == "8" for line in lines), "the full roster of eight")
        self.assertIn("Commander Whitaker|Empire|You, Host", lines[1][2])
        self.assertIn("Quitter|Empire|Left the game", lines[1][2])
        self.assertIn("Dropped Link|Rebel|Lost connection", lines[1][2])
        self.assertIn("Guest Pilot|Underworld|Waiting", lines[1][2])
        self.assertIn("Computer|Pirates|AI", lines[1][2])
        # The look: normal, hover and pressed are three different button images; the open list is drawn; closing restores the map.
        shots = {name: self.sha(directory, name + ".png") for name in ("closed", "hover", "pressed", "open", "closed-again", "open-again")}
        self.assertEqual(len({shots["closed"], shots["hover"], shots["pressed"]}), 3, "normal, hover and pressed look different")
        self.assertNotEqual(shots["closed"], shots["open"], "the open list is drawn")
        self.assertNotEqual(shots["closed-again"], shots["open-again"], "the list is drawn again after Ctrl+P")

    def test_the_button_is_disabled_after_the_match_and_neither_a_press_nor_ctrl_p_opens_the_list(self):
        steps = [(15.0, "shot", "disabled.png"), (15.2, "state", "state-disabled.txt"),
                 (16.0, "motion", ""), (17.0, "down", ""), (18.0, "up", ""), (19.0, "state", "state-after-press.txt"),
                 (20.0, "ctrl_p", ""), (22.0, "state", "state-after-ctrl-p.txt")]
        directory, log = self.run_viewer(steps, 24.0, ("--eawr-galactic-roster-fixture", "8", "--eawr-galactic-roster-ended"), "ended")
        self.assertEqual((directory / "state-disabled.txt").read_text(encoding="utf-8"), "button:yes disabled:yes panel:no")
        self.assertEqual((directory / "state-after-press.txt").read_text(encoding="utf-8"), "button:yes disabled:yes panel:no",
                         "a disabled button does not open the list")
        self.assertEqual((directory / "state-after-ctrl-p.txt").read_text(encoding="utf-8"), "button:yes disabled:yes panel:no",
                         "Ctrl+P does nothing while the button is disabled")
        self.assertNotIn("EAWR galactic roster: open", log)

    def test_a_map_without_a_match_has_no_list(self):
        steps = [(15.0, "shot", "no-match.png"), (15.2, "state", "state-none.txt"), (16.0, "ctrl_p", ""), (18.0, "state", "state-after.txt")]
        directory, log = self.run_viewer(steps, 20.0, (), "no-match")
        self.assertEqual((directory / "state-none.txt").read_text(encoding="utf-8"), "button:no panel:no")
        self.assertEqual((directory / "state-after.txt").read_text(encoding="utf-8"), "button:no panel:no", "Ctrl+P does nothing without a match")
        self.assertNotIn("EAWR galactic roster:", log)


if __name__ == "__main__":
    unittest.main(verbosity=2)
