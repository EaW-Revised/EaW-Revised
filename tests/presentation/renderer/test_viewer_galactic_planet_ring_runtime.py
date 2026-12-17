"""#9397: the planet ring is the first control of its planet group, also for controls created after it."""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

try:
    from . import test_viewer_galactic_fleet_runtime as fleets
    from . import test_viewer_galactic_planet_ui_depth_runtime as depth
    from . import test_viewer_planet_hud_runtime as support
except ImportError:
    import test_viewer_galactic_fleet_runtime as fleets
    import test_viewer_galactic_planet_ui_depth_runtime as depth
    import test_viewer_planet_hud_runtime as support

# Starts the campaign with every map filter off (the ring exists, the ability and weather icons do not), then presses the
# third filter button through the real input path: the viewer creates those icons while the rings already exist.
DRIVER = '''extends SceneTree
var frame = 0
var output = %s
var stages = {}
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func groups():
    var rows = {}
    var layer = root.find_child("GalacticPlanetUi", true, false)
    if layer == null:
        return rows
    for group in layer.get_children():
        var names = []
        for child in group.get_children():
            names.append(str(child.name))
        rows[str(group.name)] = names
    return rows
func click(point, down):
    var motion = InputEventMouseMotion.new()
    motion.position = point
    motion.global_position = point
    Input.parse_input_event(motion)
    var event = InputEventMouseButton.new()
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = down
    event.position = point
    event.global_position = point
    Input.parse_input_event(event)
func _process(_delta):
    if root.find_child("GalacticPlanetUi", true, false) == null:
        return false
    frame += 1
    if frame == 240:
        stages["before"] = groups()
        var button = current_scene.find_child("b_filters2", true, false)
        stages["button"] = button != null and button.is_visible_in_tree()
        if button != null:
            var point = button.get_global_rect().get_center()
            click(point, true)
    if frame == 244:
        var button = current_scene.find_child("b_filters2", true, false)
        if button != null:
            click(button.get_global_rect().get_center(), false)
    if frame == 420:
        stages["after"] = groups()
        var file = FileAccess.open(output + "/stages.json", FileAccess.WRITE)
        file.store_string(JSON.stringify(stages))
        file.close()
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
'''

# #10334: pan the camera to each screen edge with the real pan keys and sample every ring before and after the pan. A pan
# moves the rings that are on screen; a ring that stays where it was is a ghost the label pass kept as "culled".
PAN_DRIVER = '''extends SceneTree
var frame = 0
var output = %s
var samples = {}
var keys = {"right": KEY_RIGHT, "left": KEY_LEFT, "top": KEY_UP, "bottom": KEY_DOWN}
var order = ["right", "left", "top", "bottom"]
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func rings():
    var rows = {}
    for node in root.find_children("planet_ring_*", "TextureRect", true, false):
        if node.is_visible_in_tree():
            var center = node.get_global_rect().get_center()
            rows[str(node.name)] = {"x": center.x, "y": center.y, "w": node.size.x, "h": node.size.y}
    return rows
func press(code, down):
    # The camera pan keys go through the real key path (the cursor edge scroll polls the desktop pointer, which a rig
    # session without focus does not move).
    var key = InputEventKey.new()
    key.physical_keycode = code
    key.keycode = code
    key.pressed = down
    Input.parse_input_event(key)
func _process(_delta):
    if root.find_child("GalacticPlanetUi", true, false) == null:
        return false
    frame += 1
    if frame < 240:
        return false
    var step = (frame - 240) / 200
    var phase = (frame - 240) %% 200
    if step >= order.size():
        var file = FileAccess.open(output + "/pan.json", FileAccess.WRITE)
        file.store_string(JSON.stringify(samples))
        file.close()
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
        return false
    var edge = order[step]
    if phase == 0:
        press(keys[edge], true)
        samples[edge] = {"z": rings()}
    if phase == 190:
        samples[edge]["c"] = rings()
        press(keys[edge], false)
    return false
'''


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticPlanetRingRuntime(unittest.TestCase):
    def overview(self, fixture):
        return fleets.GalacticFleetRuntime.capture(self, fixture, False)

    def test_ring_is_the_first_control_of_its_planet_group(self):
        for fixture in ("fleet-presence", "ground-contents"):
            with self.subTest(fixture=fixture):
                data, _ = self.overview(fixture)
                rings = data["hud"]["planet_rings"]
                self.assertTrue(rings, "the overview draws planet rings")
                for ring in rings:
                    self.assertEqual(ring["index"], 0, ring)
                # The planets that show a fleet or ground stack also hold other controls: the ring stays first whichever
                # was created first. The two sets have to meet, or the check below would pass without testing anything.
                with_stack = {row["planet"] for row in data["fleet_hud"]["presence"]}
                ringed = {ring["planet"] for ring in rings}
                self.assertTrue(with_stack, "the fixture shows stacks")
                self.assertTrue(with_stack & ringed, f"no planet has both a ring and a stack: {sorted(with_stack)} {sorted(ringed)}")
                for ring in rings:
                    if ring["planet"] in with_stack:
                        self.assertGreater(ring["siblings"], 1, ring)

    def test_controls_created_after_the_ring_go_behind_it_and_before_the_name(self):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-planet-ring-late-"))
        script, report = directory / "ring.gd", directory / "report.json"
        script.write_text(DRIVER % json.dumps(directory.as_posix()), encoding="utf-8")
        campaign = depth.GalacticPlanetUiDepthRuntime.campaign(self, None)
        args = [os.environ["EAWR_GODOT_EXECUTABLE"], "--render-thread", "separate", "--resolution", "1600x900",
                "--max-fps", "60", "--fixed-fps", "60", "--path", str(support.ROOT / "apps/viewer/project"),
                "--script", str(script), "--", "--eawr-galactic", campaign, "--eawr-game-root", support.GAME_ROOT,
                "--eawr-galactic-paused", "yes", "--eawr-galactic-dismiss-story", "yes", "--eawr-galactic-filters", "0",
                "--eawr-audio", "off", "--eawr-report", str(report)]
        result = subprocess.run(args, cwd=support.ROOT, capture_output=True, text=True, timeout=600, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, f"{directory}\n{result.stdout}\n{result.stderr}")
        stages = json.loads((directory / "stages.json").read_text(encoding="utf-8"))
        self.assertTrue(stages["button"], f"the third filter button is not on screen: {directory}")

        def kind(name, prefix):
            return name.startswith(prefix)
        late = []
        for group, before in stages["before"].items():
            after = stages["after"][group]
            ring = next((name for name in after if kind(name, "planet_ring_")), None)
            if ring is None:
                continue
            self.assertEqual(after.index(ring), 0, f"{group}: {after} {directory}")
            self.assertTrue(any(kind(name, "planet_ring_") for name in before), f"{group}: no ring before the press {directory}")
            added = [name for name in after if name not in before]
            for name in added:
                self.assertGreater(after.index(name), 0, f"{group}: {name} drawn before the ring {directory}")
            name_label = next((name for name in after if kind(name, "planet_name_")), None)
            if name_label:
                self.assertEqual(after.index(name_label), len(after) - 1, f"{group}: the name is not last: {after} {directory}")
            late.extend(name for name in added if name.startswith(("planet_bonus_", "planet_weather_")))
        self.assertTrue(late, f"pressing the filter created no ability or weather icon after the rings: {directory}")

    def test_rings_follow_the_camera_at_every_screen_edge(self):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-planet-ring-pan-"))
        script, report = directory / "pan.gd", directory / "report.json"
        script.write_text(PAN_DRIVER % json.dumps(directory.as_posix()), encoding="utf-8")
        campaign = depth.GalacticPlanetUiDepthRuntime.campaign(self, None)
        args = [os.environ["EAWR_GODOT_EXECUTABLE"], "--render-thread", "separate", "--resolution", "1600x900",
                "--max-fps", "60", "--fixed-fps", "60", "--path", str(support.ROOT / "apps/viewer/project"),
                "--script", str(script), "--", "--eawr-galactic", campaign, "--eawr-game-root", support.GAME_ROOT,
                "--eawr-galactic-paused", "yes", "--eawr-galactic-dismiss-story", "yes",
                "--eawr-audio", "off", "--eawr-report", str(report)]
        result = subprocess.run(args, cwd=support.ROOT, capture_output=True, text=True, timeout=600, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, f"{directory}\n{result.stdout}\n{result.stderr}")
        samples = json.loads((directory / "pan.json").read_text(encoding="utf-8"))
        moved_edges = 0
        for edge, sample in samples.items():
            first, second = sample["z"], sample["c"]
            deltas = {name: (second[name]["x"] - first[name]["x"], second[name]["y"] - first[name]["y"])
                      for name in second if name in first}
            if not any(abs(dx) + abs(dy) > 2.0 for dx, dy in deltas.values()):
                continue  # the camera did not move at this edge (map limit): nothing to compare
            moved_edges += 1
            for name, (dx, dy) in deltas.items():
                ring = second[name]
                on_screen = (ring["x"] + ring["w"] / 2 > 0 and ring["x"] - ring["w"] / 2 < 1600
                             and ring["y"] + ring["h"] / 2 > 0 and ring["y"] - ring["h"] / 2 < 900)
                if on_screen:  # a ring left where it was while the camera moved, still reaching the screen: the ghost
                    self.assertGreater(abs(dx) + abs(dy), 0.5, f"{edge}: {name} stayed put while the camera moved: {directory}")
        self.assertTrue(moved_edges, f"the camera moved at no edge: {directory}")


if __name__ == "__main__":
    unittest.main(verbosity=2)
