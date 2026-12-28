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

# The share of the window that shows the clear colour (0.3 grey), in every frame in which a layer starts or stops being left
# out (the first map frame; a resize, during which no layer is left out; its end) and the two after it. Read just before the
# next draw, in a handler connected before the viewer's own: the layer state and the picture then both belong to the frame
# just finished. frame_post_draw comes too late after a slow frame: the next one is drawn by then.
SWITCH_DRIVER = '''extends SceneTree
var started: int = 0
var before: String = ""
var first: String = ""
var switches: int = 0
var watch: int = 0
var rows: Array = []
func _initialize() -> void:
    call_deferred("_start_preview")
func _start_preview() -> void:
    started = Time.get_ticks_msec()
    RenderingServer.frame_pre_draw.connect(_before_next_draw)
    var scene: PackedScene = load(ProjectSettings.get_setting("application/run/main_scene"))
    var viewer := scene.instantiate()
    root.add_child(viewer)
    current_scene = viewer
func _left_out() -> String:
    var names := PackedStringArray()
    for viewport in root.find_children("*", "SubViewport", true, false):
        if viewport.get_meta("eawr_gc_bypassed", false):
            names.append(String(viewport.name))
    names.sort()
    return "+".join(names)
func _clear_share(window: Image) -> float:
    var clear: int = 0
    var seen: int = 0
    for y in range(4, window.get_height(), 16):
        for x in range(4, window.get_width(), 16):
            var c := window.get_pixel(x, y)
            seen += 1
            if absf(c.r - 0.3) < 0.01 and absf(c.g - 0.3) < 0.01 and absf(c.b - 0.3) < 0.01:
                clear += 1
    return float(clear) / seen
func _before_next_draw() -> void:
    var now := _left_out()
    if now != before:
        switches += 1
        watch = 3
        if first.is_empty():
            first = now
    before = now
    if watch > 0:
        var window: Image = root.get_texture().get_image()
        window.save_png(CAPTURE % (switches * 10 + 3 - watch))
        rows.append({"switch": switches, "left_out": now, "frame": 3 - watch, "clear": _clear_share(window)})
        watch -= 1
    var elapsed := Time.get_ticks_msec() - started
    if switches == 1 and watch == 0 and root.size.x != 1100:
        root.size = Vector2i(1100, 640)
    if (switches >= 3 and now == first and watch == 0) or elapsed > 20000:
        var file := FileAccess.open((CAPTURE % 0) + ".json", FileAccess.WRITE)
        file.store_string(JSON.stringify(rows))
        file.close()
        RenderingServer.frame_pre_draw.disconnect(_before_next_draw)
        call_deferred("_close_preview")
func _close_preview() -> void:
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
'''


@unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
                     "requires the GPU route and installed FoC data")
class GalaxyLayerBypassRuntime(unittest.TestCase):
    def capture(self, fixture, bypass, script=DRIVER, captured=".png"):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-layer-bypass-"))
        name = fixture + "-" + bypass
        report, capture, driver = directory / (name + ".json"), directory / (name + captured), directory / (name + ".gd")
        driver.write_text(script.replace("CAPTURE", json.dumps(capture.as_posix())), encoding="utf-8")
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

    def switches(self, fixture, left_out):
        # #11299: a picture shown for the first time drew nothing, so the window's clear colour showed for one frame.
        _, pattern = self.capture(fixture, "yes", SWITCH_DRIVER, "-%d.png")
        rows = json.loads(pathlib.Path(str(pattern) % 0 + ".json").read_text(encoding="utf-8"))
        print(fixture, json.dumps(rows))
        self.assertEqual([(row["switch"], row["left_out"], row["frame"]) for row in rows],
                         [(switch, names, frame) for switch, names in ((1, left_out), (2, ""), (3, left_out))
                          for frame in range(3)], "every switch was seen")
        for row in rows:
            self.assertLess(row["clear"], 0.01, str(row) + ": the window shows the clear colour")

    def test_leaving_out_both_middle_layers_shows_the_background(self):
        self.switches("corruption-clean", "midforeground+midground")

    def test_leaving_out_one_middle_layer_shows_the_background(self):
        # The world then reads the midground's picture: a conquest whose script puts particles on planets gets here.
        self.switches("corruption", "midforeground")

    def test_a_layer_with_particles_is_drawn_with_the_same_picture(self):
        bypassed = self.pair("corruption")
        self.assertFalse(bypassed[2], "the midground holds the corruption haze")
        self.assertTrue(bypassed[3], "the midforeground still holds nothing")

    def test_a_layer_whose_lines_were_removed_keeps_the_same_picture(self):
        # The line owner outlives its lines, so the layer is still drawn; the picture must not depend on it either way.
        self.pair("corruption-spread-removed")
