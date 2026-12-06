"""A live capture refreshes the build strip and ground roster together."""
import math
import json
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

try:
    from . import test_viewer_planet_hud_runtime as support
except ImportError:
    import test_viewer_planet_hud_runtime as support


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class CaptureRuntime(unittest.TestCase):
    def test_ordinary_overview_ignores_center_option(self):
        from tests.presentation.renderer.space_map_test_support import decode_png

        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-center-ordinary-"))
        def render(name, *extra):
            shot = directory / (name + ".png")
            driver = directory / (name + ".gd")
            driver.write_text('''extends SceneTree
var frames = 0
func _initialize():
    call_deferred("_start")
func _start():
    current_scene = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(current_scene)
    RenderingServer.frame_post_draw.connect(_drawn)
func _drawn():
    frames += 1
    if frames == 120:
        root.get_texture().get_image().save_png(%s)
        quit()
''' % json.dumps(shot.as_posix()), encoding="utf-8")
            result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
                "--fixed-fps", "60", "--render-thread", "separate", "--path",
                str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                "--eawr-galactic", "synthetic", "--eawr-game-root", support.GAME_ROOT,
                "--eawr-galactic-paused", "yes", *extra], cwd=support.ROOT,
                capture_output=True, text=True, timeout=300, check=False)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertTrue(shot.is_file(), result.stdout + result.stderr)
            return decode_png(shot.read_bytes())

        width, height, baseline = render("baseline")
        for value in ("101", "4294967295"):
            with self.subTest(center=value):
                other_width, other_height, actual = render("center-" + value, "--eawr-galactic-center", value)
                self.assertEqual((width, height), (other_width, other_height))
                difference = sum(abs(a - b) for row_a, row_b in zip(baseline, actual)
                                 for pixel_a, pixel_b in zip(row_a, row_b)
                                 for a, b in zip(pixel_a[:3], pixel_b[:3]))
                self.assertLess(difference / (width * height * 3), 2.0)

    def test_overview_center_capture_keeps_zoom_and_centers_planet(self):
        initial, _ = support.PlanetHudRuntime.capture(self, "synthetic")
        centered, _ = support.PlanetHudRuntime.capture(self, "synthetic", "--eawr-galactic-center", "101")
        planet = next(row for row in centered["planets"] if row["id"] == 101)
        target = centered["camera"]["target"]
        self.assertAlmostEqual(target[0], planet["position"][0], delta=0.01)
        self.assertAlmostEqual(target[2], -planet["position"][1], delta=0.01)
        label = next(row for row in centered["hud"]["labels"] if row["planet"] == 101)
        self.assertAlmostEqual(label["anchor"][0], centered["camera"]["width"] / 2, delta=40)
        self.assertAlmostEqual(label["anchor"][1], centered["camera"]["height"] / 2, delta=40)
        self.assertEqual(centered["camera"]["vertical_fov"], initial["camera"]["vertical_fov"])
        self.assertAlmostEqual(math.dist(centered["camera"]["eye"], target),
                               math.dist(initial["camera"]["eye"], initial["camera"]["target"]), delta=0.01)
        self.assertEqual(centered["flights"][0]["state"], "overview")

    def test_report_driven_capture_centers_planet(self):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-center-report-"))
        report = directory / "report.json"
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--render-thread", "separate", "--quit-after", "120", "--path",
            str(support.ROOT / "apps/viewer/project"), "--", "--eawr-galactic", "synthetic",
            "--eawr-game-root", support.GAME_ROOT, "--eawr-galactic-paused", "yes",
            "--eawr-report", str(report), "--eawr-galactic-center", "101"],
            cwd=support.ROOT, capture_output=True, text=True, timeout=300, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(data["status"], "closed")
        planet = next(row for row in data["planets"] if row["id"] == 101)
        self.assertAlmostEqual(data["camera"]["target"][0], planet["position"][0], delta=0.01)
        self.assertAlmostEqual(data["camera"]["target"][2], -planet["position"][1], delta=0.01)

    def test_captured_planet_shows_build_menu_and_invading_troops(self):
        data, capture = support.PlanetHudRuntime.capture(
            self, "synthetic", "--eawr-galactic-hud-fixture", "capture-live",
            "--eawr-galactic-focus", "101", "--eawr-galactic-flight-ms", "750")
        self.assertEqual(next(row for row in data["planets"] if row["id"] == 101)["owner"], 1)
        facts = next(row for row in data["hud"]["intelligence"] if row["planet"] == 101)
        self.assertEqual(facts["owner"], 1)
        self.assertEqual(facts["structures"], 0, "defender structures are removed on capture")
        offers = data["command_bar"]["production_choices"]
        self.assertTrue(any(row["type_id"] == 1004 and row["enabled"] for row in offers),
                        "pre-fix symptom: owned captured planet has no build menu")
        self.assertEqual([row["type_id"] for row in offers], [1004],
                         "capture replaces the previous faction's choices with the new owner's list")
        ground = data["ground_hud"]
        self.assertEqual(ground["count"], "1")
        self.assertTrue(ground["caption"]["visible"], "the focused shell's Base Layout text")
        self.assertTrue(any(row["object"] == 7001 and row["enabled"]
                            for row in ground["widgets"]),
                        "pre-fix symptom: invading ground troops are hidden after capture")
        self.assertTrue(any(row["name"].startswith("Pad_") and row["visible"] and row["enabled"]
                            for row in ground["controls"]))
        self.assertEqual(ground["structures"]["capacity"], 5)
        self.assertTrue(capture.is_file())
        # A rig run can opt into a durable eye-check artifact beside its receipt.
        if directory := os.environ.get("EAWR_CAPTURE_EVIDENCE_DIR"):
            destination = pathlib.Path(directory)
            destination.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(capture, destination / "captured-planet.png")
            shutil.copyfile(capture.with_name("report.json"), destination / "captured-planet.json")


if __name__ == "__main__":
    unittest.main()
