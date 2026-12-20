"""#10790: a middle layer with nothing in it is left out of the layer chain; the picture does not change."""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
DRIVER = '''extends SceneTree
var started: int = 0
var captured: bool = false
func _initialize() -> void:
    call_deferred("_start_preview")
func _start_preview() -> void:
    var scene: PackedScene = load(ProjectSettings.get_setting("application/run/main_scene"))
    var viewer := scene.instantiate()
    root.add_child(viewer)
    current_scene = viewer
    started = Time.get_ticks_msec()
    RenderingServer.frame_post_draw.connect(_frame_drawn)
func _frame_drawn() -> void:
    if captured or Time.get_ticks_msec() - started < 3000:
        return
    captured = true
    root.get_texture().get_image().save_png(CAPTURE)
    call_deferred("_close_preview")
func _close_preview() -> void:
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
'''


@unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
                     "requires the GPU route and installed FoC data")
class GalaxyLayerBypassRuntime(unittest.TestCase):
    def capture(self, fixture, bypass):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-layer-bypass-"))
        name = fixture + "-" + bypass
        report, capture, driver = directory / (name + ".json"), directory / (name + ".png"), directory / (name + ".gd")
        driver.write_text(DRIVER.replace("CAPTURE", json.dumps(capture.as_posix())), encoding="utf-8")
        result = subprocess.run([
            os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720", "--path",
            str(ROOT / "apps/viewer/project"), "--script", str(driver), "--", "--eawr-galactic", "synthetic",
            "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
            "--eawr-galactic-hud-fixture", fixture, "--eawr-galactic-paused", "yes",
            "--eawr-galactic-layer-bypass", bypass, "--eawr-galactic-focus", "101", "--eawr-galactic-flight-ms", "750",
            "--eawr-hud", "off", "--eawr-lighting", "sh", "--eawr-environment", "map",
            "--eawr-shadows", "on", "--eawr-report", str(report)],
            cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        log = result.stdout + result.stderr
        (directory / (name + ".log")).write_text(log, encoding="utf-8")
        self.assertEqual(result.returncode, 0, log)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(data["status"], "closed", data.get("failure"))
        self.assertNotIn("ERROR:", log)
        return data, capture

    def pair(self, fixture):
        from PIL import Image, ImageChops
        with_bypass, picture = self.capture(fixture, "yes")
        without, other = self.capture(fixture, "no")
        self.assertEqual([layer["bypassed"] for layer in without["scene_layers"]], [False] * 4)
        difference = ImageChops.difference(Image.open(picture).convert("RGB"), Image.open(other).convert("RGB"))
        self.assertIsNone(difference.getbbox(), fixture + ": the picture must not depend on the bypass")
        return [layer["bypassed"] for layer in with_bypass["scene_layers"]]

    def test_empty_middle_layers_are_left_out_with_the_same_picture(self):
        bypassed = self.pair("corruption-clean")
        self.assertEqual(bypassed[0:2], [False, False], "the world and background layers are always drawn")
        self.assertEqual(bypassed[2:], [True, True], "nothing is drawn in the middle layers of this galaxy")

    def test_a_layer_with_particles_is_drawn_with_the_same_picture(self):
        bypassed = self.pair("corruption")
        self.assertFalse(bypassed[2], "the midground holds the corruption haze")
        self.assertTrue(bypassed[3], "the midforeground still holds nothing")

    def test_a_layer_whose_lines_were_removed_keeps_the_same_picture(self):
        # The line owner outlives its lines, so the layer is still drawn; the picture must not depend on it either way.
        self.pair("corruption-spread-removed")
