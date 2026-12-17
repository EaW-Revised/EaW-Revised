"""#10359: Remake's intro goals (Story_SandBox_Empire_Web_Way_Full) complete on STORY_GENERIC CLOSE_STORY_DIALOG, so after the
summary is closed and reopened the Completed tab lists them (retail WST-84). Pictures of the Active and Completed tabs
are kept (before-close, after-close-completed). Skips when the host does not have the mod."""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

from tests.presentation.renderer import test_viewer_galactic_command_bar_runtime as support

ROOT, RUNTIME, GAME_ROOT = support.ROOT, support.RUNTIME, support.GAME_ROOT
CAMPAIGN = "GC_Mini_Web_Way_Imperial"

DRIVER = '''extends SceneTree
var steps = JSON.parse_string(%(steps)s)
var shots = %(shots)s
var index = 0
var wait = 0.0
var done = false
var started = 0
func _initialize(): call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
    started = Time.get_ticks_msec()
func press(position):
    var motion = InputEventMouseMotion.new()
    motion.position = position
    motion.global_position = position
    Input.parse_input_event(motion)
    for down in [true, false]:
        var event = InputEventMouseButton.new()
        event.button_index = MOUSE_BUTTON_LEFT
        event.pressed = down
        event.position = position
        event.global_position = position
        Input.parse_input_event(event)
func _process(delta):
    if done: return false
    if Time.get_ticks_msec() - started < 25000: return false
    wait -= delta
    if wait > 0.0: return false
    if index >= steps.size():
        done = true
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
        return false
    var step = steps[index]
    index += 1
    wait = 3.0
    if step[0] == "click": press(Vector2(step[1], step[2]))
    elif step[0] == "shot": root.get_texture().get_image().save_png(shots + "/" + step[1] + ".png")
    return false
'''


@unittest.skipUnless(RUNTIME and GAME_ROOT, "needs the pinned Godot and the installed game")
class RemakeSummary(unittest.TestCase):
    def mod_chain(self):
        chain = os.environ.get("EAWR_REMAKE_MOD_CHAIN")
        if not chain:
            self.skipTest("no Remake chain on this host")
        return chain

    def launch(self, name, steps):
        shots = pathlib.Path(tempfile.gettempdir()) / "story-summary-remake" / name
        shots.mkdir(parents=True, exist_ok=True)
        report, driver = shots / "report.json", shots / "driver.gd"
        driver.write_text(DRIVER % {"steps": repr(json.dumps(steps)), "shots": json.dumps(shots.as_posix())}, encoding="utf-8")
        arguments = ["--eawr-galactic", CAMPAIGN, "--eawr-game-root", GAME_ROOT, "--eawr-mod-root", self.mod_chain(),
                     "--eawr-galactic-paused", "no", "--eawr-report", str(report)]
        # The driver ends the run after its last step; a viewer that lingers on exit is stopped (its pictures and report stand).
        try:
            result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
                                     "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--", *arguments],
                                    cwd=ROOT, capture_output=True, text=True, timeout=240, check=False)
            log = result.stdout + result.stderr
        except subprocess.TimeoutExpired as expired:
            log = (expired.stdout or b"").decode("utf-8", "replace") if isinstance(expired.stdout, bytes) else (expired.stdout or "")
        (shots / "viewer.log").write_text(log, encoding="utf-8")
        self.assertTrue(report.is_file(), log[-4000:])
        return json.loads(report.read_text(encoding="utf-8"))

    @staticmethod
    def centre(rect):
        x, y, w, h = rect
        return x + w / 2, y + h / 2

    def test_closing_the_intro_summary_completes_its_goals(self):
        probe = self.launch("probe", [["shot", "probe"]])
        summary = probe["story_summary"]
        self.assertTrue(summary["visible"], "the Remake intro opens the summary")
        rows = {row["name"]: row for row in summary["controls"]}
        close = ["click", *self.centre(rows["IDC_SUMMARY_DIALOG_CLOSE_BUTTON"]["rect"])]
        completed = ["click", *self.centre(rows["IDC_RADIO_COMPLETED"]["rect"])]
        button = next(row for row in probe["command_bar"]["controls"] if row["name"].lower() == "b_story_arc_g")
        story = ["click", *self.centre(button["hit_rect"])]
        report = self.launch("close-reopen", [["shot", "1-before-close"], close, story, completed, ["shot", "2-completed-tab"]])
        after = report["story_summary"]
        self.assertEqual(after["tab"], "completed")
        done = [goal for goal in after["goals"] if goal["completed"]]
        self.assertTrue(done, "closing the summary completed the intro goals: %s" % after["goals"])


if __name__ == "__main__":
    unittest.main()
