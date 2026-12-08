"""#9689: a GC command-bar shell mesh on MeshAlphaScroll.fx is drawn, and it scrolls.

Awakening of the Clone Wars (Workshop 3387971722) authors a `Scroll` mesh in i_galactic_controls.alo on MeshAlphaScroll.fx
with UVScrollRate (0, 0.1176): retail draws it over the command bar's lower panel and moves its texture along V, also while
the game is paused (docs/behaviour/hud-command-bar.md, HCB-M1..M5). The HUD used to find no blend for the shader and dropped
the mesh. The viewer runs the paused campaign with a fixed 30 fps frame step, so the HUD clock advances by a known amount
between two stills; the panel behind the unit cards must differ between them and the rest of the galaxy picture must not.
"""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")
CAMPAIGN = "Story_Awakening_of_the_Clone_Wars_Republic"
MOD_ID = "3387971722"
# Frames after the HUD node exists: the first still, then four seconds of HUD clock at the 30 fps step.
FIRST_FRAME, SECOND_FRAME = 45, 165

DRIVER = '''extends SceneTree
var found := 0
var frames := 0
func _initialize(): call_deferred("start")
func start():
    var scene = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(scene)
    current_scene = scene
    RenderingServer.frame_post_draw.connect(drawn)
func drawn():
    if found == 0:
        if root.find_child("*EawrTacticalHud*", true, false) == null: return
        found = 1
    frames += 1
    if frames == %d: root.get_texture().get_image().save_png(%s)
    if frames == %d:
        root.get_texture().get_image().save_png(%s)
        RenderingServer.frame_post_draw.disconnect(drawn)
        call_deferred("finish")
func finish():
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
'''


def aotcw_root():
    """The mod beside the Remake mod in the host's workshop folder, or EAWR_GC_HUD_SCROLL_MOD_ROOT; None when absent."""
    explicit = os.environ.get("EAWR_GC_HUD_SCROLL_MOD_ROOT")
    if explicit:
        return explicit if pathlib.Path(explicit).is_dir() else None
    remake = os.environ.get("EAWR_REMAKE_MOD_ROOT")
    candidate = pathlib.Path(remake).parent / MOD_ID if remake else None
    return str(candidate) if candidate and candidate.is_dir() else None


@unittest.skipUnless(RUNTIME and GAME_ROOT and os.environ.get("EAWR_GODOT_EXECUTABLE") and aotcw_root(),
                     "requires the GPU viewer, installed FoC and the Awakening of the Clone Wars mod")
class GcHudScrollRuntime(unittest.TestCase):
    def run_viewer(self, directory):
        first, second = directory / "first.png", directory / "second.png"
        report, driver = directory / "report.json", directory / "driver.gd"
        driver.write_text(DRIVER % (FIRST_FRAME, json.dumps(first.as_posix()), SECOND_FRAME,
                                    json.dumps(second.as_posix())), encoding="utf-8")
        result = subprocess.run([
            os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720", "--fixed-fps", "30",
            "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-game-root", GAME_ROOT, "--eawr-mod-root", aotcw_root(), "--eawr-galactic", CAMPAIGN,
            "--eawr-galactic-paused", "yes", "--eawr-galactic-ai", "off", "--eawr-galactic-dismiss-story", "yes",
            "--eawr-report", str(report), "--eawr-audio", "off"],
            cwd=ROOT, capture_output=True, text=True, timeout=600, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue(first.is_file() and second.is_file(), result.stdout + result.stderr)
        return first, second, result.stdout + result.stderr

    def test_scroll_mesh_is_drawn_and_moves_while_paused(self):
        from PIL import Image, ImageChops

        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-hud-scroll-"))
        first, second, log = self.run_viewer(directory)
        self.assertNotIn("MeshAlphaScroll.fx has no HUD blend", log)
        before, after = Image.open(first).convert("RGB"), Image.open(second).convert("RGB")
        self.assertEqual(before.size, (1280, 720))
        width, height = before.size

        def changed(box):
            difference = ImageChops.difference(before.crop(box), after.crop(box)).convert("L")
            return sum(1 for value in difference.getdata() if value > 12)

        # The lower panel of the command bar (the unit-card area) holds the Scroll mesh; the galaxy above is paused.
        panel = (int(width * 0.18), int(height * 0.855), int(width * 0.77), int(height * 0.985))
        galaxy = (0, 0, width, int(height * 0.70))
        print(f"GC HUD scroll stills: {first} {second}; panel changed {changed(panel)}, galaxy changed {changed(galaxy)}")
        self.assertGreater(changed(panel), 200, "the scrolling panel mesh does not move between the stills")
        self.assertLess(changed(galaxy), 50, "the paused galaxy picture changed between the stills")


if __name__ == "__main__":
    unittest.main()
