"""Interactive land must follow the real window without a capture camera config."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
RUNTIME = os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT")

DRIVER = '''extends SceneTree
var rows = []
var output = ""
var begun = false
var ready_frames = 0
var phase_frame = 0
var frames = 0
func arg(name, fallback):
    var args = OS.get_cmdline_user_args()
    var i = args.find(name)
    return args[i + 1] if i >= 0 else fallback
func pair(v): return [v.x, v.y]
func snapshot(stage):
    var loading = root.find_child("EawrLoadingScreen", true, false)
    var row = {"stage":stage, "window":pair(root.size), "viewport":pair(root.get_visible_rect().size), "target":pair(root.get_texture().get_size()), "scale_factor":root.content_scale_factor, "scale_size":pair(root.content_scale_size), "scale_mode":root.content_scale_mode}
    if loading != null:
        row["loading_rect"] = pair(loading.size)
        row["loading_visible"] = loading.is_visible_in_tree()
    rows.append(row)
    var file = FileAccess.open(output + ".viewport.json", FileAccess.WRITE)
    file.store_string(JSON.stringify(rows, "  "))
    file.close()
func _initialize():
    output = arg("--eawr-report", "user://viewport.json")
    root.content_scale_factor = float(arg("--probe-scale", "1"))
    root.size_changed.connect(func(): snapshot("size_changed"))
    snapshot("load")
    var instance = load("res://main.tscn").instantiate()
    root.add_child(instance)
    current_scene = instance
func key(code, pressed):
    var event = InputEventKey.new()
    event.keycode = code
    event.physical_keycode = code
    event.pressed = pressed
    Input.parse_input_event(event)
func pointer(pressed):
    var event = InputEventMouseButton.new()
    event.button_index = MOUSE_BUTTON_MIDDLE
    event.ctrl_pressed = true
    event.pressed = pressed
    event.position = root.get_visible_rect().size * Vector2(0.8, 0.3)
    Input.parse_input_event(event)
func _process(_delta):
    frames += 1
    if frames > 900:
        snapshot("timeout")
        quit(2)
        return false
    # The window manager may clamp the initial decorated window to the
    # desktop. Request the real client size again after the first resize notification.
    var requested = Vector2i(int(arg("--probe-width", "0")), int(arg("--probe-height", "0")))
    if frames == 3 and (root.size.x < requested.x or root.size.y < requested.y):
        root.borderless = true
        root.max_size = requested
        root.size = requested
    if frames < 10: return false
    if not begun:
        var loading = root.find_child("EawrLoadingScreen", true, false)
        if loading == null: return false
        var screen = loading.get_parent()
        if not screen.get_meta("loading_ready", false): return false
        ready_frames += 1
        if ready_frames == 1:
            snapshot("ready")
            root.get_texture().get_image().save_png(output + ".ready.png")
            root.size -= Vector2i(80, 40)
        if ready_frames < 8: return false
        snapshot("ready_resized")
        key(KEY_ENTER, true)
        begun = true
        return false
    phase_frame += 1
    if phase_frame == 2: key(KEY_ENTER, false)
    if phase_frame == 10:
        snapshot("begin")
        root.get_texture().get_image().save_png(output + ".battle.png")
        root.propagate_notification(Node.NOTIFICATION_APPLICATION_FOCUS_IN)
        key(KEY_RIGHT, true)
    if phase_frame == 14: key(KEY_CTRL, true)
    if phase_frame == 15: pointer(true)
    if phase_frame == 17:
        var motion = InputEventMouseMotion.new()
        motion.position = root.get_visible_rect().size * Vector2(0.8, 0.3) + Vector2(40, 0)
        motion.ctrl_pressed = true
        motion.relative = Vector2(40, 0)
        Input.parse_input_event(motion)
    if phase_frame == 19: pointer(false)
    if phase_frame == 20: key(KEY_CTRL, false)
    if phase_frame == 30:
        key(KEY_RIGHT, false)
        root.size -= Vector2i(80, 40)
    if phase_frame == 40:
        snapshot("resized")
        root.get_texture().get_image().save_png(output + ".resized.png")
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
'''


LOBBY_DRIVER = '''extends SceneTree
func find(name): return root.find_child(name, true, false)
func settle():
    for frame in range(12): await process_frame
    await RenderingServer.frame_post_draw
func arg(name):
    var args = OS.get_cmdline_user_args()
    return args[args.find(name) + 1]
func _initialize():
    call_deferred("run")
func run():
    var output = arg("--probe-output")
    var scene = load("res://main.tscn").instantiate()
    root.add_child(scene)
    current_scene = scene
    for frame in range(1800):
        await process_frame
        if find("EawrSetupPreview") != null and find("IDC_STAGING_MAP_LIST") != null: break
    var types = find("IDC_GAME_TYPE_LIST")
    var maps = find("IDC_STAGING_MAP_LIST")
    var preview = find("EawrSetupPreview")
    if types == null or maps == null or preview == null:
        quit(2)
        return
    await settle()
    types.select(0)
    await settle()
    var rows = []
    for name in ["Naboo", "Dagobah", "Yavin", "Hoth"]:
        for i in range(maps.item_count):
            if maps.get_item_text(i).contains(name):
                maps.select(i)
                break
        await settle()
        var markers = []
        var emblems = 0
        for backing in preview.get_children():
            if backing.is_queued_for_deletion(): continue
            var centre = backing.position + backing.size * 0.5
            markers.append([centre.x / preview.size.x, centre.y / preview.size.y])
            for child in backing.get_children():
                if child is TextureRect and child.visible: emblems += 1
        var texture = preview.texture
        rows.append({"map": name, "texture": [texture.get_width(), texture.get_height()] if texture else [0, 0],
            "markers": markers, "emblems": emblems})
        root.get_texture().get_image().save_png(output.path_join(name.to_lower() + ".png"))
    var file = FileAccess.open(output.path_join("lobby.json"), FileAccess.WRITE)
    file.store_string(JSON.stringify(rows))
    file.close()
    quit()
'''

# Stock land starts as fractions of the map from its upper left (map data), Naboo, Dagobah, Yavin, Hoth.
LOBBY_STARTS = {
    "Naboo": (4980, [(935, 4155), (4189, 4055)]),
    "Dagobah": (4980, [(1049, 2355), (3963, 2833), (2580, 4049)]),
    "Yavin": (4360, [(1103, 3419), (3272, 953)]),
    "Hoth": (4360, [(2875, 2407), (728, 3152)]),
}


@unittest.skipUnless(RUNTIME, "requires the rig viewer and installed FoC data")
class LandViewportGpu(unittest.TestCase):
    def test_land_lobby_map_preview(self):
        """WSS-10/63: the land lobby shows the map's own picture with an emblem or number at each start."""
        retained = os.environ.get("EAWR_LAND_HUD_CAPTURE_DIR") or os.environ.get("EAWR_JOB_LAND_HUD_CAPTURE_DIR")
        for resolution in ("1920x1080", "1280x720"):
            directory = Path(tempfile.mkdtemp(prefix="eawr-land-lobby-"))
            driver = directory / "lobby.gd"
            driver.write_text(LOBBY_DRIVER, encoding="utf-8")
            result = subprocess.run([
                os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", resolution, "--max-fps", "60",
                "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--", "--eawr-skirmish-setup",
                "--eawr-setup-profile", str(directory / "profile.txt"), "--eawr-audio", "off",
                "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
                "--eawr-font-cache", os.environ.get("EAWR_FONT_CACHE", str(ROOT / "out/fonts")),
                "--probe-output", str(directory)],
                cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=300)
            self.assertEqual(result.returncode, 0, result.stdout[-6000:])
            rows = json.loads((directory / "lobby.json").read_text(encoding="utf-8"))
            if retained:
                for name in LOBBY_STARTS:
                    shutil.copy(directory / (name.lower() + ".png"),
                                Path(retained) / f"lobby-{name.lower()}-{resolution}.png")
            self.assertEqual([row["map"] for row in rows], list(LOBBY_STARTS))
            for row in rows:
                size, starts = LOBBY_STARTS[row["map"]]
                with self.subTest(resolution=resolution, map=row["map"]):
                    self.assertEqual(row["texture"], [512, 512], row)
                    self.assertEqual(row["emblems"], 2, row)
                    self.assertEqual(len(row["markers"]), len(starts), row)
                    for (x, y), (fx, fy) in zip(starts, row["markers"]):
                        self.assertAlmostEqual(fx, 0.05 + 0.9 * x / size, delta=0.006, msg=str(row))
                        self.assertAlmostEqual(fy, 0.05 + 0.9 * (1 - y / size), delta=0.006, msg=str(row))

    def run_view(self, domain, size, scale):
        directory = Path(tempfile.mkdtemp(prefix=f"eawr-{domain}-viewport-"))
        driver = directory / "viewport.gd"
        driver.write_text(DRIVER, encoding="utf-8")
        report = directory / "view.json"
        map_name = "_mp_land_naboo.ted" if domain == "land" else "_mp_space_coruscant.ted"
        command = [os.environ["EAWR_GODOT_EXECUTABLE"],
                   "--resolution", f"{size[0]}x{size[1]}", "--max-fps", "30",
                   "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                   "--eawr-map", "data/art/maps/" + map_name,
                   "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"], "--eawr-report", str(report),
                   "--eawr-populate", "--eawr-live-session", "skirmish", "--eawr-camera-interactive",
                   "--eawr-live-begin", "manual", "--eawr-skirmish-players", "1,2",
                   "--eawr-skirmish-slot", "1:Rebel:0:human", "--eawr-skirmish-slot", "2:Empire:1:human",
                   "--eawr-skirmish-fleet", "1:none", "--eawr-skirmish-fleet", "2:none",
                   "--eawr-map-effects", "off", "--eawr-lighting", "sh", "--eawr-environment", "map",
                   "--eawr-shadows", "on", "--eawr-audio", "off", "--probe-scale", str(scale),
                   "--probe-width", str(size[0]), "--probe-height", str(size[1])]
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        rows = json.loads(Path(str(report) + ".viewport.json").read_text(encoding="utf-8"))
        stages = {row["stage"]: row for row in rows}
        for stage in ("load", "ready", "ready_resized", "begin", "resized"):
            self.assertIn(stage, stages, rows)
            row = stages[stage]
            self.assertEqual(row["scale_mode"], 0, row)  # CONTENT_SCALE_MODE_DISABLED
            self.assertEqual(row["scale_factor"], scale, row)
            # The root texture is the window scaled by the content scale factor (engine fact, any probe scale);
            # the visible rect is the window divided by it, which the loading-screen checks below rely on.
            for extent, window in zip(row["target"], row["window"]):
                expected = window * scale
                # Exact unless the scaled window is a half pixel, which the engine rounds.
                self.assertAlmostEqual(extent, expected, delta=0.0 if expected == int(expected) else 0.5, msg=row)
        granted = stages["ready"]["window"]
        if all(got >= want for got, want in zip(granted, size)):
            self.assertEqual(granted, list(size), stages)
        self.assertEqual(stages["ready"]["loading_rect"], stages["ready"]["viewport"], stages)
        self.assertEqual(stages["begin"]["viewport"], stages["ready_resized"]["viewport"], stages)
        self.assertEqual(stages["ready_resized"]["loading_rect"], stages["ready_resized"]["viewport"], stages)
        self.assertFalse(stages["begin"]["loading_visible"], stages)
        self.assertNotEqual(stages["resized"]["viewport"], stages["begin"]["viewport"], stages)
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertFalse(data.get("failure"), data.get("failure"))
        if domain == "land":
            camera = data["map_camera"]
            self.assertFalse(camera["capture_locked"], camera)
            self.assertGreater(camera["events_routed"], 0, camera)
            self.assertGreater(camera["resize_notifications"], 0, camera)
            self.assertNotEqual(camera["final"]["target"][::2],
                                [camera["initial"]["target_source"][0], -camera["initial"]["target_source"][1]], camera)
            self.assertNotEqual(camera["final"]["yaw_degrees"], camera["initial"]["yaw_degrees"], camera)
            viewport = data["capture_identity"]["viewport"]
            # The identity records whole pixels; the visible rect is fractional when the content scale is not 1.
            for recorded, visible in zip((viewport["width"], viewport["height"]), stages["resized"]["viewport"]):
                self.assertAlmostEqual(recorded, visible, delta=0.5, msg=stages["resized"])
            self.assertTrue(any(row["drawn"] and row["owner"] == 1 for row in data["land_live"]["pose_trace"]))
        if any(got < want for got, want in zip(granted, size)):
            # Every other check above ran at the granted size; only the requested-size claim was not tested.
            self.skipTest(f"the host granted a {granted[0]}x{granted[1]} window for the requested "
                          f"{size[0]}x{size[1]}: its screen is smaller than the case; run on a host with a larger screen")
        return directory


def _case(domain, size, scale):
    def run(self):
        self.run_view(domain, size, scale)
    return run


# One test per case (not subTests): the rig runner counts a case that passes and a case that skips
# separately, and a suite with a skipped subTest would record no pass at all.
for _domain, _name in (("land", "window_and_input_matrix"), ("space", "window_control_matrix")):
    for _size in ((2558, 1360), (3840, 2160)):
        for _scale in (1.0, 1.5):
            _label = f"test_{_domain}_{_name}_{_size[0]}x{_size[1]}_scale{str(_scale).replace('.', '_')}"
            setattr(LandViewportGpu, _label, _case(_domain, _size, _scale))


if __name__ == "__main__":
    unittest.main()
