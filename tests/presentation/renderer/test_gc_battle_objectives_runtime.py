"""#9404: a campaign space battle shows the Mission Objectives panel (header and the primary line)."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")
STOCK_CAMPAIGN = "Sandbox_Equal_Footing_Underworld"

DRIVER = '''extends SceneTree
var battle_frames := 0
func _initialize(): call_deferred("start")
func start():
    var scene = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(scene)
    current_scene = scene
    RenderingServer.frame_post_draw.connect(drawn)
func drawn():
    if root.find_child("CampaignSpaceBattleReady", true, false) == null: return
    battle_frames += 1
    if battle_frames >= 120:
        RenderingServer.frame_post_draw.disconnect(drawn)
        root.get_texture().get_image().save_png(%s)
        call_deferred("finish")
func finish():
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
'''


@unittest.skipUnless(RUNTIME and GAME_ROOT and os.environ.get("EAWR_GODOT_EXECUTABLE"),
                     "requires installed game and GPU viewer")
class GcBattleObjectivesRuntime(unittest.TestCase):
    def test_space_battle_shows_the_primary_objective(self):
        # 16:9 and 21:9 at the eye-check size (owner 12-03): the panel hugs the right edge whatever the aspect.
        for size in ((1280, 720), (1920, 1080), (2560, 1080)):
            with self.subTest(resolution=f"{size[0]}x{size[1]}"):
                self.check_objective(size)

    def check_objective(self, size):
        directory = Path(tempfile.mkdtemp(prefix="eawr-gc-objectives-"))
        capture, report, driver = directory / "battle.png", directory / "report.json", directory / "driver.gd"
        driver.write_text(DRIVER % json.dumps(capture.as_posix()), encoding="utf-8")
        result = subprocess.run([
            os.environ["EAWR_GODOT_EXECUTABLE"], "--render-thread", "separate", "--resolution", f"{size[0]}x{size[1]}",
            "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-game-root", GAME_ROOT, "--eawr-galactic", STOCK_CAMPAIGN,
            "--eawr-galactic-battle", "synthetic", "--eawr-galactic-battle-frames", "3600",
            "--eawr-lighting", "sh", "--eawr-shadows", "on", "--eawr-environment", "map",
            "--eawr-report", str(report), "--eawr-audio", "off"], cwd=ROOT,
            capture_output=True, text=True, timeout=600, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("EAWR handoff phase: tactical-ready", result.stdout + result.stderr)
        objectives = json.loads((directory / "tactical.json").read_text(encoding="utf-8"))["hud"]["objectives"]
        print(f"GC objectives capture: {capture}")
        # The master text of TEXT_TEST_OBJECTIVE_HEADER and of TEXT_TACTICAL_PRIMARY_SPACE_ATTACK / _DEFEND, numbered.
        self.assertTrue(objectives["shown"], objectives)
        self.assertTrue(objectives["header"], objectives)
        self.assertEqual(len(objectives["lines"]), 1, objectives)
        self.assertTrue(objectives["lines"][0].startswith("1. ") and len(objectives["lines"][0]) > 6, objectives)
        x, y, width, height = objectives["rect"]
        self.assertGreater(width, 0, objectives)
        self.assertGreater(height, 0, objectives)
        self.assertLessEqual(x + width, size[0] + 0.5, objectives)  # the panel hugs the right edge, inside the screen
        self.assertLessEqual(y + height, size[1], objectives)


if __name__ == "__main__":
    unittest.main()
