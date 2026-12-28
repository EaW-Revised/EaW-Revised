"""#6759: the galactic pause shows the pause button lit and a "Game Paused" banner with a Resume Game button at the top
centre; Resume Game (like the button) plays again. Native input on the stock campaign."""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")
CAMPAIGN = "Sandbox_Equal_Footing_Underworld"
WIDTH, HEIGHT = 1280, 720


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires the GPU route and installed FoC data")
class GalacticPauseBannerRuntime(unittest.TestCase):
    @staticmethod
    def driver(clicks):
        """One native left click on the named node's centre (or one key, "KEY_...") at each (seconds, name); the run closes 3 s
        after the last."""
        body = "".join(('''    if elapsed > %s and not done_%d:
        done_%d = true
        for pressed in [true, false]:
            var event = InputEventKey.new()
            event.keycode = %s
            event.physical_keycode = %s
            event.pressed = pressed
            Input.parse_input_event(event)
''' % (at, index, index, name, name)) if name.startswith("KEY_") else ('''    if elapsed > %s and not done_%d:
        done_%d = true
        var node = root.find_child("%s", true, false)
        assert(node != null, "%s is not in the tree")
        var at = node.get_global_rect().get_center()
        var motion = InputEventMouseMotion.new()
        motion.position = at
        motion.global_position = at
        Input.parse_input_event(motion)
        for pressed in [true, false]:
            var event = InputEventMouseButton.new()
            event.position = at
            event.global_position = at
            event.button_index = MOUSE_BUTTON_LEFT
            event.pressed = pressed
            Input.parse_input_event(event)
''' % (at, index, index, name, name)) for index, (at, name) in enumerate(clicks))
        flags = "".join("var done_%d = false\n" % index for index in range(len(clicks)))
        close_at = (clicks[-1][0] if clicks else 14.0) + 3.0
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
''' % (flags, body, close_at)

    def view(self, clicks, campaign=CAMPAIGN, extra=("--eawr-galactic-paused", "no", "--eawr-galactic-dismiss-story", "yes")):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-pause-banner-"))
        report = directory / "report.json"
        script = directory / "driver.gd"
        script.write_text(self.driver(clicks), encoding="utf-8")
        settings = directory / "settings.txt"
        settings.write_text("eawr-settings 1\ngameplay.space_pauses_galactic=1\n", encoding="utf-8")
        command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "%dx%d" % (WIDTH, HEIGHT), "--path",
                   str(ROOT / "apps/viewer/project"), "--script", str(script), "--",
                   "--eawr-galactic", campaign, "--eawr-game-root", GAME_ROOT, "--eawr-report", str(report),
                   "--eawr-settings-file", str(settings), *extra]
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        log = result.stdout + result.stderr
        (directory / "viewer.log").write_text(log, encoding="utf-8")
        self.assertEqual(result.returncode, 0, log)
        self.assertTrue(report.is_file(), log)
        self.assertNotIn("ERROR:", log)
        return json.loads(report.read_text(encoding="utf-8"))

    @staticmethod
    def pause_button(data):
        return next(row for row in data["command_bar"]["controls"] if row["name"] == "b_play_pause")

    def test_pause_lights_the_button_and_shows_the_banner_until_resumed(self):
        paused = self.view([(14.0, "b_play_pause")])
        self.assertEqual(paused["live_session"]["pause_depth"], 1, "the press paused the galactic clock")
        self.assertTrue(self.pause_button(paused)["pressed"], "the pause button is drawn lit while paused")
        banner = paused["pause_banner"]
        self.assertIsNotNone(banner["paused_banner"], "a paused map shows the banner")
        text = banner["paused_banner"]["text"]
        self.assertTrue(text and text != "TEXT_GAME_PAUSED", "the banner text comes from the text database: %r" % text)
        x, y, w, h = banner["paused_banner"]["rect"]
        self.assertAlmostEqual(x + w / 2, WIDTH / 2, delta=WIDTH * 0.02, msg="the banner is centred")
        self.assertLess(y, HEIGHT * 0.15, "the banner hangs at the top of the screen")
        rx, ry, rw, rh = banner["resume_rect"]
        self.assertAlmostEqual(rx + rw / 2, WIDTH / 2, delta=WIDTH * 0.02, msg="Resume Game is centred under it")
        self.assertGreater(ry, y, "Resume Game is under the banner text")
        self.assertFalse(banner["quit_visible"], "the map has no Quit Game button")

        resumed = self.view([(14.0, "b_play_pause"), (17.0, "EawrResumeGame")])
        self.assertEqual(resumed["live_session"]["pause_depth"], 0, "Resume Game plays again")
        self.assertFalse(self.pause_button(resumed)["pressed"], "the button is dim again")
        self.assertIsNone(resumed["pause_banner"]["paused_banner"], "the banner is gone")

        again = self.view([(14.0, "b_play_pause"), (17.0, "b_play_pause")])
        self.assertEqual(again["live_session"]["pause_depth"], 0, "the button toggles back to play")
        self.assertIsNone(again["pause_banner"]["paused_banner"])

    def assert_log(self, data, *, depth, shown, visible):
        self.assertEqual(data["story_summary"]["visible"], visible, data["story_summary"])
        self.assertEqual(data["live_session"]["pause_depth"], depth, data["live_session"])
        self.assertEqual(self.pause_button(data)["pressed"], shown, "the button shows the player's pause only")
        self.assertEqual(data["pause_banner"]["paused_banner"] is not None, shown, "the banner shows the player's pause only")

    def test_the_mission_log_holds_the_galaxy_without_the_pause_banner(self):
        """WST-96, HCB-73: the log stops the galaxy without looking like the player's pause, and closing it gives back the
        state it found. The intro opens the log by itself."""
        extra = ("--eawr-galactic-paused", "no")
        close, log = "IDC_SUMMARY_DIALOG_CLOSE_BUTTON", "b_story_arc_g"
        opened = self.view([(14.0, close), (17.0, log)], extra=extra)
        self.assert_log(opened, depth=1, shown=False, visible=True)
        closed = self.view([(14.0, close), (17.0, log), (20.0, close)], extra=extra)
        self.assert_log(closed, depth=0, shown=False, visible=False)
        both = self.view([(14.0, close), (17.0, "b_play_pause"), (20.0, log)], extra=extra)
        self.assert_log(both, depth=2, shown=True, visible=True)
        # The key that pauses the map does nothing while the log is up.
        kept = self.view([(14.0, close), (17.0, "b_play_pause"), (20.0, log), (23.0, "KEY_SPACE"),
                          (26.0, close)], extra=extra)
        self.assert_log(kept, depth=1, shown=True, visible=False)

    def test_the_escape_menu_holds_the_galaxy_without_the_pause_banner(self):
        """HCB-73: the menu's own hold is not the player's pause either."""
        opened = self.view([(14.0, "KEY_ESCAPE")])
        self.assertTrue(opened["save_controls"]["visible"], opened["save_controls"])
        self.assert_log(opened, depth=1, shown=False, visible=False)

    def test_quick_save_while_paused_advances_nothing(self):
        """#10150: a paused galaxy keeps stepping with its clock frozen, through F6 (a nested pause), the save, Enter and
        Escape; none of that changes what the player sees."""
        saves = tempfile.mkdtemp(prefix="eawr-pause-save-")
        data = self.view([(14.0, "b_play_pause"), (20.0, "KEY_F6"), (28.0, "KEY_ENTER"), (31.0, "KEY_ESCAPE")],
            extra=("--eawr-galactic-paused", "no", "--eawr-galactic-dismiss-story", "yes", "--eawr-save-dir", saves))
        self.assertEqual(data["save_controls"]["saved"], 1, data["save_controls"])
        self.assertFalse(data["save_controls"]["visible"], "Enter and Escape closed the menu")
        session = data["live_session"]
        steps = session["paused_steps"]
        self.assertTrue(steps, session)
        first = steps[0]
        self.assertEqual([step["pause_depth"] for step in steps], [1, 2, 1], "the save menu holds one nested pause")
        self.assertEqual(session["pause_depth"], 1, "the player's pause outlasts the save")
        self.assertEqual(session["galactic_frame"], first["galactic_frame"], steps)
        for value in ("galactic_frame", "population", "fleets", "units", "credits"):
            self.assertEqual({step[value] for step in steps}, {first[value]}, (value, steps))
        # About 20 s of pause at 30 ticks a second: the session kept stepping with no input.
        self.assertGreater(session["seen_session_tick"] - first["session_tick"], 200, steps)
        # #10260: those publications show nothing new, so the viewer keeps what it drew.
        self.assertGreater(session["unchanged_publications"], 200, session["paused_refreshes"])
        self.assertLess(sum(session["paused_refreshes"].values()), 20, session["paused_refreshes"])

    def test_space_shows_pause_banner_without_a_prompt(self):
        paused = self.view([(14.0, "KEY_SPACE")], campaign="Sandbox_Gateways_Rebel", extra=("--eawr-galactic-paused", "no",
            "--eawr-galactic-dismiss-story", "yes", "--eawr-galactic-ai", "off"))
        self.assertEqual(paused["live_session"]["pause_depth"], 1)
        self.assertIsNotNone(paused["pause_banner"]["paused_banner"])

    def test_resume_game_is_refused_where_the_pause_button_is(self):
        """The clock controls are closed in this preview (the pause button is disabled, as in a multiplayer role without
        the clock): the map starts paused, the banner shows, Resume Game is drawn refused and a press on it does nothing,
        exactly like the button."""
        extra = ("--eawr-galactic-paused", "yes", "--eawr-galactic-seat", "1")
        idle = self.view([], campaign="synthetic", extra=extra)
        self.assertFalse(self.pause_button(idle)["enabled"], "this preview has the clock controls closed")
        self.assertIsNotNone(idle["pause_banner"]["paused_banner"], "the paused map shows its banner")
        self.assertFalse(idle["pause_banner"]["resume_enabled"], "Resume Game is refused like the button")
        pressed = self.view([(14.0, "EawrResumeGame")], campaign="synthetic", extra=extra)
        self.assertTrue(pressed["paused"], "a refused Resume Game leaves the game paused")
        self.assertEqual(pressed["live_session"]["pause_depth"], idle["live_session"]["pause_depth"])
        self.assertEqual(pressed["live_session"]["submitted_orders"], idle["live_session"]["submitted_orders"],
                         "a refused Resume Game submits no order")
        self.assertIsNotNone(pressed["pause_banner"]["paused_banner"])


if __name__ == "__main__":
    unittest.main()
