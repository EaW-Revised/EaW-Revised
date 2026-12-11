"""#10058, GBT-10: the open build tray wears the bar's scrolling shell art, moving, and never squeezed.

Awakening of the Clone Wars (Workshop 3387971722) authors a `Scroll` mesh on MeshAlphaScroll.fx behind its production
slots (docs/behaviour/hud-command-bar.md, HCB-M1..M5): retail moves its texture along V while the game is paused. The tray's
back is drawn from the bar's own shell mesh, so it must scroll with the same clock and keep the art's authored texel size
(the bar's art tiles; it is never stretched to the panel). The viewer runs the paused campaign with a fixed 30 fps step, so
the HUD clock advances by a known amount between two stills of the open tray.
"""
import json
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")
CAMPAIGN = "Story_Awakening_of_the_Clone_Wars_Republic"
MOD_ID = "3387971722"

DRIVER = '''extends SceneTree
var frame = 0
var elapsed = 0.0
var seen = -1
var opened = -1
var done = false
var first_path = %(first)s
var second_path = %(second)s
func _initialize(): call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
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
func finish():
    done = true
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
func _process(delta):
    elapsed += delta
    if done or elapsed < 1.0: return false
    frame += 1
    if frame < 80: return false
    var handle = root.find_child("GalacticBuildTrayHandle", true, false)
    if seen < 0 and handle != null and handle.is_visible_in_tree(): seen = frame
    if seen > 0 and opened < 0 and frame == seen + 20:
        press(handle.get_global_rect().get_center())
        opened = frame
    if opened > 0 and frame == opened + 40: root.get_texture().get_image().save_png(first_path)
    # Four seconds of the fixed 30 fps HUD clock later.
    if opened > 0 and frame == opened + 40 + 120:
        root.get_texture().get_image().save_png(second_path)
        finish()
    if frame > 900: finish()
    return false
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
class BuildTrayScrollRuntime(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = pathlib.Path(os.environ.get("EAWR_TRAY_SCROLL_OUT") or tempfile.mkdtemp(prefix="eawr-gc-tray-scroll-"))
        cls.directory.mkdir(parents=True, exist_ok=True)
        cls.layer = cls.directory / "revised"
        layer_xml = cls.layer / "Data/XML"
        layer_xml.mkdir(parents=True, exist_ok=True)
        for name in ("RevisedBuildTray.xml", "RevisedBuildTrayGroups.xml"):
            shutil.copyfile(ROOT / "tools/revised_build_tray" / name, layer_xml / name)

    def run_viewer(self, name, size):
        settings = self.directory / (name + ".cfg")
        settings.write_text("eawr-settings 1\nrevised_layer_enabled=1\ngameplay.galactic_build_tray=1\nmigrate.build_tray_choices=1\nrevised_layer_path="
                            + self.layer.as_posix() + "\n",
                            encoding="utf-8")
        first, second = self.directory / (name + "-first.png"), self.directory / (name + "-second.png")
        report, driver = self.directory / (name + ".json"), self.directory / (name + ".gd")
        driver.write_text(DRIVER % {"first": json.dumps(first.as_posix()), "second": json.dumps(second.as_posix())},
                          encoding="utf-8")
        result = subprocess.run([
            os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", size, "--fixed-fps", "30",
            "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-game-root", GAME_ROOT, "--eawr-mod-root", aotcw_root(), "--eawr-galactic", CAMPAIGN,
            "--eawr-galactic-paused", "yes", "--eawr-galactic-ai", "off", "--eawr-galactic-dismiss-story", "yes",
            "--eawr-settings-file", str(settings), "--eawr-report", str(report), "--eawr-audio", "off",
            "--eawr-environment", "map", "--eawr-lighting", "sh", "--eawr-shadows", "on"],
            cwd=ROOT, capture_output=True, text=True, timeout=600, check=False)
        log = result.stdout + result.stderr
        (self.directory / (name + ".log")).write_text(log, encoding="utf-8")
        self.assertEqual(result.returncode, 0, log)
        self.assertTrue(first.is_file() and second.is_file(), log)
        return first, second, json.loads(report.read_text(encoding="utf-8"))

    def test_the_open_tray_back_scrolls_and_keeps_the_art_proportions(self):
        from PIL import Image, ImageChops

        first, second, data = self.run_viewer("aotcw-1600x900", "1600x900")
        print(f"AOTCW tray stills: {first} {second}")
        tray = data["build_tray"]
        self.assertTrue(tray["open"], tray)
        self.assertEqual(tray["backdrop"]["source"], "bar", tray["backdrop"])
        self.assertGreater(tray["backdrop"]["back_layers"], 0, tray["backdrop"])
        # The art keeps the size it has on the bar and repeats up the tall panel: more than one row, not one sample stretched.
        self.assertGreater(tray["backdrop"]["back_rows"], 1, ("the back is one stretched sample of the bar's art", tray["backdrop"]))
        before, after = Image.open(first).convert("RGB"), Image.open(second).convert("RGB")
        x, y, width, height = (int(round(value)) for value in tray["panel_rect"])
        # The inside of the panel, clear of the frame band, the entries drawn on it and the header text: an area the
        # moving art shows through between the entries; all of it must change with the HUD clock.
        panel = (x + 4, y + 4, x + width - 4, y + height - 4)
        difference = ImageChops.difference(before.crop(panel), after.crop(panel)).convert("L")
        moved = sum(1 for value in difference.getdata() if value > 12)
        print(f"tray back changed {moved} of {(panel[2] - panel[0]) * (panel[3] - panel[1])} px")
        self.assertGreater(moved, 500, "the tray back does not move with the bar's scrolling art")
        # The galaxy outside the HUD stays still (paused).
        galaxy = ImageChops.difference(before.crop((0, 0, 1600, int(y) - 8)), after.crop((0, 0, 1600, int(y) - 8))).convert("L")
        self.assertLess(sum(1 for value in galaxy.getdata() if value > 12), 50, "the paused galaxy changed")


if __name__ == "__main__":
    unittest.main()
