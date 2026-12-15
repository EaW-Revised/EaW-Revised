"""#9634 follow-up: the pending-prompt music ends when the player retreats at the prompt.

The pending battle prompt starts the faction's battle-pending music (WGP-26/46). Fight hands it on to the loading
screen and the tactical child; Auto-Resolve ends with the result summary, whose dismissal returns the galaxy to its
strategic playlist (WGP-24/185). Retreat at the prompt (DEV-43, a Revised feature) loads no battle and shows no summary,
so it must end the prompt's music the same way: the unforced strategic ambient music, once, with no pending music left
queued. Each case runs a real campaign session (the "prompt-save" proof leaves the prompt to native input), waits for the
real prompt and clicks its real Retreat button with a left press and release; the audio state comes from the report.
"""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

try:
    from . import test_viewer_planet_hud_runtime as support
    from .campaign_space_cases import qualified_campaign_arguments
except ImportError:
    import test_viewer_planet_hud_runtime as support
    from campaign_space_cases import qualified_campaign_arguments

DRIVER = r'''extends SceneTree
var instance
var elapsed = 0.0
var beat = 0.0
var stage = 0
var clicked_at = 0.0
var hidden_at = 0.0
var facts = {"stages": []}
func _initialize():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func control(parent, name):
    return null if parent == null else parent.find_child(name, true, false)
func mouse_button(point, pressed):
    var event = InputEventMouseButton.new()
    event.position = point
    event.global_position = point
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = pressed
    Input.parse_input_event(event)
func mouse_move(point):
    var event = InputEventMouseMotion.new()
    event.position = point
    event.global_position = point
    event.relative = Vector2.ZERO
    Input.parse_input_event(event)
func finish(error):
    facts["error"] = error
    var file = FileAccess.open(@@FACTS@@, FileAccess.WRITE)
    file.store_string(JSON.stringify(facts))
    file.close()
    instance.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit(0 if error == "" else 2)
func _process(delta):
    elapsed += delta
    beat += delta
    if elapsed > 240:
        finish("the pending prompt never became ready")
        return false
    if beat < 0.15:
        return false
    beat = 0.0
    var battle = control(instance, "CampaignBattleDialog")
    var retreat = control(battle, @@BUTTON@@)
    if stage == 0:
        if retreat == null or not retreat.is_visible_in_tree(): return false
        var fight = control(battle, "choice_button_left")
        if fight == null or not fight.is_visible_in_tree() or fight.is_disabled(): return false
        if retreat.is_disabled():
            finish("The button is not offered at this prompt: " + str(retreat.tooltip_text))
            return false
        facts["offered"] = true
        var point = retreat.get_global_rect().get_center()
        mouse_move(point)
        stage = 1
        return false
    if stage == 1:
        var point = retreat.get_global_rect().get_center()
        mouse_button(point, true)
        stage = 2
        return false
    if stage == 2:
        mouse_button(retreat.get_global_rect().get_center(), false)
        clicked_at = elapsed
        stage = 3
        return false
    if stage == 3 and @@BUTTON@@ == "choice_button_left":
        # Fight: the tactical child loads behind the pending music (WGP-26); wait for its ready host, then settle.
        if control(instance, "CampaignSpaceBattleReady") != null and hidden_at == 0.0:
            hidden_at = elapsed
        if hidden_at > 0.0 and elapsed - hidden_at > @@SETTLE@@:
            finish("")
        elif elapsed - clicked_at > 180.0:
            finish("Fight did not reach the tactical battle")
    elif stage == 3 and @@BUTTON@@ == "choice_button_right":
        # Auto-Resolve: the progress dialog, then the result summary; the pending music plays through both (WGP-185).
        var done = control(instance, "IDC_CONTINUE_BUTTON")
        if done != null and done.is_visible_in_tree() and hidden_at == 0.0:
            hidden_at = elapsed
        if hidden_at > 0.0 and elapsed - hidden_at > @@SETTLE@@:
            finish("")
        elif elapsed - clicked_at > 240.0:
            finish("Auto-Resolve did not reach its result summary")
    elif stage == 3:
        # The accepted order leaves the prompt; then the galaxy runs on for a while with whatever music is left.
        if (battle == null or not battle.is_visible_in_tree()) and hidden_at == 0.0:
            hidden_at = elapsed
            facts["hidden_after"] = elapsed - clicked_at
        if hidden_at > 0.0 and elapsed - hidden_at > @@SETTLE@@:
            finish("")
        elif elapsed - clicked_at > 60.0:
            finish("the prompt did not close after Retreat")
    return false
'''


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class PendingRetreatMusicRuntime(unittest.TestCase):
    def run_driver(self, settle, button="pending_retreat"):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-retreat-music-"))
        report, driver, facts = (directory / name for name in ("report.json", "driver.gd", "facts.json"))
        driver.write_text(DRIVER.replace("@@FACTS@@", json.dumps(facts.as_posix())).replace(
            "@@SETTLE@@", repr(float(settle))).replace("@@BUTTON@@", json.dumps(button)), encoding="utf-8")
        result = subprocess.run([
            os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-game-root", support.GAME_ROOT, "--eawr-report", str(report)]
            + qualified_campaign_arguments("prompt-save"),
            cwd=support.ROOT, capture_output=True, text=True, timeout=900)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue(facts.is_file(), result.stdout + result.stderr)
        found = json.loads(facts.read_text(encoding="utf-8"))
        self.assertEqual(found["error"], "", found)
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        print("pending retreat music: music queue", data["galactic_audio"]["music"], "mode", data["galactic_audio"]["mode"],
              "files:", directory)
        return data, found

    def test_retreat_at_the_prompt_ends_the_pending_music(self):
        # Compare with the normal end (WGP-185): the strategic playlist is playing again, unforced, in strategic mode.
        data, found = self.run_driver(settle=6.0)
        self.assertEqual(data["battle_dialog"]["choices"], 1, found)
        audio = data["galactic_audio"]
        pending = [row for row in audio["music"] if not row.startswith("Galactic_Map_")]
        self.assertEqual(len(pending), 1, "the prompt started its pending music exactly once and nothing re-queued it: %s" % audio)
        self.assertEqual(audio["mode"], "strategic_ambient", audio)
        self.assertTrue(audio["music"][-1].startswith("Galactic_Map_Rebel_Music_Event "), audio)
        self.assertEqual(data["failure"], "")

    def test_fight_keeps_the_pending_music_into_the_loading_screen(self):
        # The release must not fire for Fight: the conflict stands behind the closed prompt and FoC carries the pending
        # stream into the loading screen (WGP-26), so no strategic ambient cue may interrupt it before the child battle.
        data, found = self.run_driver(settle=3.0, button="choice_button_left")
        audio = data["galactic_audio"]
        first_pending = next(index for index, row in enumerate(audio["music"]) if not row.startswith("Galactic_Map_"))
        self.assertEqual([row for row in audio["music"][first_pending:] if row.startswith("Galactic_Map_")], [], audio)
        self.assertEqual(audio["mode"], "tactical", audio)
        self.assertEqual(data["failure"], "")

    def test_auto_resolve_keeps_the_pending_music_until_the_summary_closes(self):
        # The release must not fire between the closed prompt and the result summary either: the result dialog is open,
        # and the pending music (stock authors no summary music) stays until it closes (WGP-185).
        data, found = self.run_driver(settle=3.0, button="choice_button_right")
        audio = data["galactic_audio"]
        self.assertEqual(data["battle_dialog"]["phase"], "summary", data["battle_dialog"])
        self.assertEqual(audio["mode"], "battle_pending", audio)
        self.assertEqual([row.split(" ")[0] for row in audio["music"]],
                         ["Galactic_Map_Rebel_Music_Event", "Tactical_Battle_Loading_Loop_Event"], audio)
        self.assertEqual(data["failure"], "")


if __name__ == "__main__":
    unittest.main()
