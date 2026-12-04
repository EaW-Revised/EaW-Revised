"""#9289 (WGP-127): the galaxy HUD's advisor droid moves when an advisor popup is accepted, and rests again afterwards.

The viewer runs in a real window (a window size the rig can hold, 1600x900 and 1680x720) with the test advisor flag, which posts
two lines (enemy approach, control changed). The driver records the droid's corner of the root viewport every frame with a
timestamp and the popup label's alpha. Checks:
  * the viewer's report counts one shell-clip request per accepted popup and both clips ran to the end;
  * the pixels at the droid's left edge change while the popup is up and are the same again long after it;
  * a shell mod (Remake 4.0 chain, EAWR_REMAKE_MOD_ROOT) behaves the same.
Pictures: EAWR_DROID_PICTURES_DIR keeps every frame crop (timestamped) and the trace for before/after sheets.
"""
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

from tests.presentation.renderer import test_viewer_galactic_command_bar_runtime as support

SIZES = [tuple(int(part) for part in item.split("x")) for item in os.environ.get("EAWR_DROID_SIZES", "1600x900,1680x720").split(",")]
REMAKE_CHAIN = ("3229239424", "2794270450", "1770851727")

DRIVER = '''extends SceneTree
var elapsed = 0.0
var recorded = 0
var seen_popups = 0
var was_visible = false
var quiet_frames = 0
var instance
var rest = null
var frames = []
var trace = {"error": "", "frames": []}
func _initialize():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
    root.mode = Window.MODE_WINDOWED
    root.size = Vector2i(WIDTH, HEIGHT)
    root.position = Vector2i(0, 0)
func finish(error):
    trace["error"] = error
    trace["client_size"] = [root.size.x, root.size.y]
    trace["crop"] = [CROP_X, CROP_Y, CROP_W, CROP_H]
    var out = FileAccess.open(TRACE, FileAccess.WRITE)
    out.store_string(JSON.stringify(trace))
    out.close()
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit(0 if error == "" else 2)
func _process(delta):
    elapsed += delta
    if elapsed > 240.0:
        finish("timed out after " + str(recorded) + " frames and " + str(seen_popups) + " popups")
        return false
    var label = root.find_child("GalacticApproachAdvisor", true, false)
    if label == null or root.size.y < 100: return false
    var alpha = label.modulate.a if label.visible else 0.0
    var image = root.get_viewport().get_texture().get_image()
    var crop = image.get_region(Rect2i(CROP_X, CROP_Y, CROP_W, CROP_H))
    DirAccess.make_dir_recursive_absolute(CAPTURE)
    crop.save_png(CAPTURE + "/f_" + ("%04d" % recorded) + ".png")
    trace["frames"].append([recorded, Time.get_ticks_usec() / 1000000.0, alpha, label.text if label.visible else ""])
    recorded += 1
    if alpha > 0.0 and not was_visible: seen_popups += 1
    was_visible = alpha > 0.0
    if seen_popups >= 2 and alpha <= 0.0: quiet_frames += 1
    if quiet_frames > QUIET_FRAMES or recorded > 2400:
        finish("" if seen_popups >= 2 else "only " + str(seen_popups) + " popups appeared")
    return false
'''


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticAdvisorDroidRuntime(unittest.TestCase):
    def run_viewer(self, name, width, height, campaign, seat=None, chain=None, fixture=None):
        keep = os.environ.get("EAWR_DROID_PICTURES_DIR")
        base = pathlib.Path(keep) if keep else pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-droid-"))
        directory = base / f"{name}_{width}x{height}"
        if directory.exists():
            shutil.rmtree(directory)
        directory.mkdir(parents=True)
        cache = directory / "fonts"
        extracted = subprocess.run([sys.executable, str(support.ROOT / "tools/fonts/extract_eaw_fonts.py"),
            "--game-root", support.GAME_ROOT, "--out", str(cache), "--allow-unknown-build", "--json"],
            capture_output=True, text=True, timeout=120)
        self.assertEqual(extracted.returncode, 0, extracted.stdout + extracted.stderr)
        # The droid's corner of the window, in window pixels: the shell is bottom-left anchored in the 16:9 area, which a wider
        # window centres, and it scales with the height.
        left = max(0, int((width - height * 16 / 9) / 2))
        crop = (left, int(height * 0.50), int(height * 0.30), int(height * 0.24))
        driver = directory / "driver.gd"
        source = DRIVER.replace("WIDTH", str(width)).replace("HEIGHT", str(height)) \
            .replace("CROP_X", str(crop[0])).replace("CROP_Y", str(crop[1])) \
            .replace("CROP_W", str(crop[2])).replace("CROP_H", str(crop[3])) \
            .replace("QUIET_FRAMES", "150") \
            .replace("TRACE", json.dumps((directory / "trace.json").as_posix())) \
            .replace("CAPTURE", json.dumps((directory / "frames").as_posix()))
        driver.write_text(source, encoding="utf-8")
        report = directory / "report.json"
        args = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", f"{width}x{height}",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", campaign, "--eawr-galactic-paused", "yes",
            "--eawr-game-root", support.GAME_ROOT, "--eawr-font-cache", str(cache),
            "--eawr-lighting", "sh", "--eawr-environment", "map", "--eawr-shadows", "on",
            "--eawr-galactic-test-advisor", "--eawr-report", str(report)]
        if seat is not None:
            args += ["--eawr-galactic-seat", str(seat)]
        if fixture:
            args += ["--eawr-galactic-hud-fixture", fixture]
        if chain:
            args += ["--eawr-mod-root", ";".join(chain)]
        result = subprocess.run(args, cwd=support.ROOT, capture_output=True, text=True, timeout=600)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        print(f"ADVISOR-DROID {name} {width}x{height}", directory, flush=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("Assertion failed", result.stdout + result.stderr)
        trace = json.loads((directory / "trace.json").read_text(encoding="utf-8"))
        self.assertEqual(trace["error"], "", trace["error"])
        return directory, trace, json.loads(report.read_text(encoding="utf-8"))

    def assert_droid_moved(self, directory, trace, report, width, height):
        clip = report["command_bar"]["shell_clip"]
        self.assertIsNotNone(clip, "the stock shell binds its clip")
        self.assertTrue(clip["path"].endswith("_idle_00.ala"), clip["path"])
        # One request per accepted popup, and both clips ran to the end; none is left playing.
        self.assertEqual(clip["requests"], 2, clip)
        self.assertEqual(clip["completed"], 2, clip)
        self.assertFalse(clip["active"], clip)
        self.assertEqual(report["command_bar"]["meshes"] > 0, True)
        # Pixels of the droid's left edge, from the recorded crops (needs PIL on the host; the report checks above stand alone).
        try:
            from PIL import Image, ImageChops
        except ImportError:
            self.skipTest("no PIL on this host: the frame checks run on the copied-back frames")
        frames = trace["frames"]
        strip = max(8, int(height * 0.045))
        def edge(index):
            image = Image.open(directory / "frames" / f"f_{index:04d}.png").convert("L")
            return image.crop((0, 0, strip, image.size[1]))
        rest = edge(frames[-1][0])
        shown = [f for f in frames if f[2] > 0.0]
        self.assertTrue(shown, "a popup was shown")
        def difference(index):
            diff = ImageChops.difference(edge(index), rest)
            return sum(diff.getdata()) / (diff.size[0] * diff.size[1])
        moved = max(difference(f[0]) for f in shown)
        later = [f for f in frames if f[1] - shown[-1][1] > 1.0 and f[2] <= 0.0]
        self.assertTrue(later, "frames after the last popup were recorded")
        settled = max(difference(f[0]) for f in later)
        self.assertGreater(moved, 0.3, f"the droid's edge changes while a popup is up ({directory})")
        self.assertLess(settled, 0.05, f"the droid is back at rest long after the popup ({directory})")

    def test_stock_droid_moves_on_an_advisor_message(self):
        for width, height in SIZES:
            with self.subTest(size=f"{width}x{height}"):
                directory, trace, report = self.run_viewer("stock-empire", width, height, "synthetic", seat=3, fixture="history")
                self.assert_droid_moved(directory, trace, report, width, height)

    def test_each_faction_shows_its_own_droid_moving(self):
        width, height = SIZES[0]
        for seat, faction in ((1, "rebel"), (4, "underworld")):
            with self.subTest(faction=faction):
                directory, trace, report = self.run_viewer(f"stock-{faction}", width, height, "synthetic", seat=seat, fixture="history")
                self.assertEqual(report["command_bar"]["faction"], faction)
                self.assert_droid_moved(directory, trace, report, width, height)

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_ROOT"), "requires the Remake mod chain")
    def test_remake_chain_droid_moves_on_an_advisor_message(self):
        workshop = pathlib.Path(os.environ["EAWR_REMAKE_MOD_ROOT"]).parent
        chain = [str(workshop / item) for item in REMAKE_CHAIN]
        for width, height in SIZES:
            with self.subTest(size=f"{width}x{height}"):
                directory, trace, report = self.run_viewer("remake", width, height, "GC_Full_Web_Way_Imperial", chain=chain)
                clip = report["command_bar"]["shell_clip"]
                if clip is None:
                    self.fail("the Remake shell stays static: no clip bound; see viewer.log for the one notice")
                self.assert_droid_moved(directory, trace, report, width, height)


if __name__ == "__main__":
    unittest.main()
