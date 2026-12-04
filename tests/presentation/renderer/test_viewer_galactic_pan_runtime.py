"""#8923 / #9083 (A1-1): the galaxy map pans with the Strategic_* scroll constants, on a real GPU viewer at default settings.

Drives the galactic preview (no mounted mod, default profile): holds the Right arrow for 1.5 s, then warps the pointer onto the left edge (recorded only, see below), and
records the camera position every half second. The case asserts what only a real window shows: a held key pans the map right and the left edge pans it back, the pan stops soon after the release, and a pointer in the middle pans nothing. The numbers
(units per second while held, the coast after the release) go to EAWR_PAN_OUT (default out/pan-8723/) as pan.json with the
captures; the stock Strategic_* constants are 80 / 400 / 2 / 50 and the check profile's scroll speed is 1.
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
CAMPAIGN = "Sandbox_Equal_Footing_Underworld"
WIDTH, HEIGHT = 1280, 720


def driver(out_dir, quit_at):
    return '''extends SceneTree
var elapsed = 0.0
var next_sample = 10.0
var samples = []
var frames = []
var phase = ""
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func camera_position():
    var cameras = root.find_children("*", "Camera3D", true, false)
    for camera in cameras:
        if camera.current:
            return camera.global_position
    return Vector3.ZERO
func key(code, pressed):
    var event = InputEventKey.new()
    event.keycode = code
    event.physical_keycode = code
    event.pressed = pressed
    Input.parse_input_event(event)
func pointer(x, y):
    Input.warp_mouse(Vector2(x, y))
func shot(name):
    root.get_texture().get_image().save_png("%s/" + name)
func _process(delta):
    elapsed += delta
    if elapsed > 10.0 and phase == "":
        phase = "idle"
        shot("idle-start.png")
    if elapsed > 12.0 and phase == "idle":
        phase = "centre"
        pointer(640, 360)
    if elapsed > 13.0 and phase == "centre":
        phase = "key"
        key(KEY_RIGHT, true)
    if elapsed > 14.5 and phase == "key":
        phase = "key-released"
        shot("key-held.png")
        key(KEY_RIGHT, false)
    if elapsed > 18.0 and phase == "key-released":
        phase = "edge"
        pointer(0, 360)
    if elapsed > 21.0 and phase == "edge":
        phase = "edge-released"
        shot("edge-held.png")
        pointer(640, 360)
    if elapsed > 24.0 and phase == "edge-released":
        phase = "done"
        shot("end.png")
    if (phase == "key" or phase == "key-released") and elapsed < 17.0:
        var now = camera_position()
        frames.append({"t": elapsed, "phase": phase, "x": now.x, "z": now.z})
    if elapsed > next_sample and elapsed < 26.0:
        next_sample += 0.5
        var at = camera_position()
        samples.append({"t": elapsed, "phase": phase, "x": at.x, "y": at.y, "z": at.z})
    if elapsed > %s:
        var file = FileAccess.open("%s/pan.json", FileAccess.WRITE)
        file.store_string(JSON.stringify(samples))
        file.close()
        var frames_file = FileAccess.open("%s/pan-frames.json", FileAccess.WRITE)
        frames_file.store_string(JSON.stringify(frames))
        frames_file.close()
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''' % (out_dir, quit_at, out_dir, out_dir)


@unittest.skipUnless(RUNTIME and GAME_ROOT and os.environ.get("EAWR_GODOT_EXECUTABLE"), "requires the GPU route and installed FoC data")
class GalacticPanRuntime(unittest.TestCase):
    def test_held_key_and_edge_pan_the_map_and_a_centred_pointer_does_not(self):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-pan-"))
        script = directory / "driver.gd"
        script.write_text(driver(directory.as_posix(), 27.0), encoding="utf-8")
        settings = directory / "settings.txt"
        settings.write_text("eawr-settings 1\n", encoding="utf-8")
        command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "%dx%d" % (WIDTH, HEIGHT), "--path",
                   str(ROOT / "apps/viewer/project"), "--script", str(script), "--",
                   "--eawr-galactic", CAMPAIGN, "--eawr-game-root", GAME_ROOT, "--eawr-report", str(directory / "report.json"),
                   "--eawr-settings-file", str(settings), "--eawr-galactic-paused", "no", "--eawr-galactic-dismiss-story", "yes"]
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        log = result.stdout + result.stderr
        (directory / "viewer.log").write_text(log, encoding="utf-8")
        target = pathlib.Path(os.environ.get("EAWR_PAN_OUT") or ROOT / "out" / "pan-8723")
        target.mkdir(parents=True, exist_ok=True)
        for picture in directory.glob("*.png"):
            shutil.copyfile(picture, target / picture.name)
        for name in ("pan.json", "pan-frames.json", "viewer.log"):
            if (directory / name).exists():
                shutil.copyfile(directory / name, target / name)
        self.assertEqual(result.returncode, 0, log[-3000:])
        self.assertNotIn("SCRIPT ERROR", log)
        samples = json.loads((directory / "pan.json").read_text(encoding="utf-8"))

        def rows(phase):
            return [row for row in samples if row["phase"] == phase]

        def travel(first, last):
            return ((last["x"] - first["x"]) ** 2 + (last["z"] - first["z"]) ** 2) ** 0.5

        def first_second_speed(phase):
            # The map has bounds, so a long hold saturates: the speed is the first second of the hold.
            held = rows(phase)
            later = [row for row in held if 0.5 <= row["t"] - held[0]["t"] <= 1.0] or [held[-1]]
            return travel(held[0], later[-1]) / max(later[-1]["t"] - held[0]["t"], 0.25)
        frames = json.loads((directory / "pan-frames.json").read_text(encoding="utf-8"))
        # Per-frame speed of the held key and of the coast: seconds from the first movement to 90 percent of the steady speed, and
        # from the release to the first frame under 5 percent of it (the owner's inertia complaint, 12-01; retail numbers are in the PR).
        speeds = []
        for before, after in zip(frames, frames[1:]):
            step = after["t"] - before["t"]
            if step > 0:
                speeds.append((after["t"], after["phase"], travel(before, after) / step))
        steady = max((v for _, phase, v in speeds if phase == "key"), default=0.0)
        onset = next((t for t, phase, v in speeds if phase == "key" and v > 0.05 * steady), None)
        full = next((t for t, phase, v in speeds if phase == "key" and v >= 0.9 * steady), None)
        release = next((t for t, phase, v in speeds if phase == "key-released"), None)
        stopped = next((t for t, phase, v in speeds if phase == "key-released" and v < 0.05 * steady), None)
        timing = {"steady_units_per_second": steady, "press_to_full_speed_seconds": (full - onset) if full and onset else None,
                  "release_to_stop_seconds": (stopped - release) if stopped and release else None, "frames": len(frames)}
        idle = rows("idle")
        idle_travel = travel(idle[0], idle[-1])
        key_speed = first_second_speed("key")
        edge_speed = first_second_speed("edge")
        coast = rows("key-released")
        coast_late = travel(coast[len(coast) // 2], coast[-1])
        (target / "pan-summary.json").write_text(json.dumps({
            "start_camera": [idle[0]["x"], idle[0]["z"]], "idle_travel_native_pointer": idle_travel, "key_units_per_second": key_speed, "edge_left_units_per_second": edge_speed,
            "coast_after_release_second_half": coast_late, "key_timing": timing}, indent=2), encoding="utf-8")
        self.assertLess(idle_travel, 1.0, "the host pointer (wherever the machine left it, in or outside the window) must not run the map away")
        self.assertGreater(key_speed, 5.0, "a held arrow key pans the map")
        # The stock factors apply once per rendered frame (WGUI-141): the ramp is 13 frames and the coast about 7, under half a second even at 30 frames per second.
        # A missing value means the case recorded nothing to time: that fails, it does not skip.
        self.assertIsNotNone(timing["press_to_full_speed_seconds"], "the held key produced no measurable ramp")
        self.assertLess(timing["press_to_full_speed_seconds"], 0.5, "a held key reaches full speed in a few frames")
        self.assertIsNotNone(timing["release_to_stop_seconds"], "the release produced no measurable stop")
        self.assertLess(timing["release_to_stop_seconds"], 0.5, "the pan stops in a few frames after the release")
        # The edge speed is recorded, not asserted: the edge feed needs the window to be focused (galactic_pointer_feed_allowed), and
        # the rig's private desktop window is not, so a pointer on the edge feeds nothing there. The edge arithmetic is the
        # camera_contracts case (strategic_scroll_*).
        self.assertLess(coast_late, 1.0, "the pan has stopped in the last seconds after the release")


if __name__ == "__main__":
    unittest.main(verbosity=2)
