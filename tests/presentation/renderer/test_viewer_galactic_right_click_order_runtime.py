"""#9286 (review of PR #9409): a galaxy right CLICK orders the selected fleet at the button's release; a right drag and both-buttons turns never do.

Drives the synthetic galaxy of the fleet-drag fixture with injected pointer events (the same viewport and navigation the fleet-drag
world case uses): the overview is centred on planet 101, the 101 badge is clicked (selecting the planet), the fleet's member cell is
clicked (selecting the fleet), then the scenario's buttons go down and up over planet 102. The order count is read from the viewer's
own report (`fleet_hud.drag.orders`, `live_session.submitted_orders`) and the camera eye of the galaxy report:

* click: right press and release without moving: one order to planet 102 (a plain right click still orders the fleet);
* drag: no order; the default mapping scrolls only with right-button scroll enabled, and the alternate mapping scrolls;
* two buttons (right then left, left then right, right then middle, middle then right), with both-buttons rotate off AND on: no
  order, even without any pointer travel (the galaxy turn switch is inactive: the camera stays where it was).
"""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

try:
    from . import test_viewer_galactic_fleet_drag_runtime as drag_support
    from . import test_viewer_planet_hud_runtime as support
except ImportError:
    import test_viewer_galactic_fleet_drag_runtime as drag_support
    import test_viewer_planet_hud_runtime as support

DRIVER = '''extends SceneTree
var elapsed = 0.0
var viewport: SubViewport
var events = JSON.parse_string(@EVENTS@)
var next_event = 0
var out = "@OUT@"
var facts = {"clicked_cell": "", "log": []}
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    viewport = SubViewport.new()
    viewport.size = Vector2i(1280, 720)
    viewport.handle_input_locally = true
    viewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS
    root.add_child(viewport)
    viewport.add_child(instance)
    viewport.notify_mouse_entered()
    current_scene = viewport
func mask_of(down):
    var mask = 0
    for index in down:
        mask |= (1 << (int(index) - 1))
    return mask
func button(point, index, pressed, down):
    var event = InputEventMouseButton.new()
    event.button_index = index
    event.pressed = pressed
    event.position = point
    event.global_position = point
    event.button_mask = mask_of(down)
    viewport.push_input(event, true)
func motion(point, offset, down):
    var event = InputEventMouseMotion.new()
    event.position = point
    event.global_position = point
    event.relative = offset
    event.button_mask = mask_of(down)
    viewport.push_input(event, true)
func run(event):
    var point = Vector2(event.get("x", 0.0), event.get("y", 0.0))
    match event["kind"]:
        "click_cell":
            for name in event["names"]:
                var cell = current_scene.find_child(name, true, false)
                if cell and cell.is_visible_in_tree():
                    facts["clicked_cell"] = name
                    var center = cell.get_global_rect().get_center()
                    motion(center, Vector2.ZERO, [])
                    button(center, MOUSE_BUTTON_LEFT, true, [1])
                    button(center, MOUSE_BUTTON_LEFT, false, [])
                    return
        "wheel_down":
            button(point, MOUSE_BUTTON_WHEEL_DOWN, true, [])
            button(point, MOUSE_BUTTON_WHEEL_DOWN, false, [])
        "button":
            button(point, int(event["index"]), event["pressed"], event["down"])
        "motion":
            motion(point, Vector2(event.get("rx", 0.0), event.get("ry", 0.0)), event["down"])
func _process(delta):
    elapsed += delta
    if elapsed < 1.5: return false
    var t = elapsed - 1.5
    while next_event < events.size() and events[next_event]["t"] <= t:
        run(events[next_event])
        next_event += 1
    if next_event >= events.size() and t > events[events.size() - 1]["t"] + 1.5:
        viewport.get_texture().get_image().save_png(out + "/end.png")
        var file = FileAccess.open(out + "/driver.json", FileAccess.WRITE)
        file.store_string(JSON.stringify(facts))
        file.close()
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
'''

LEFT, RIGHT, MIDDLE, WHEEL_DOWN = 1, 2, 3, 5
# Press order of two buttons, whatever the both-buttons-rotate switch says: no pair of buttons is a right click.
CHORDS = {"right_then_left": (RIGHT, LEFT), "left_then_right": (LEFT, RIGHT),
          "right_then_middle": (RIGHT, MIDDLE), "middle_then_right": (MIDDLE, RIGHT)}


def select_and_zoom_out():
    """The focused planet's first visible member cell selects its fleet; a wheel notch back returns the camera to the overview."""
    return [{"t": 1.0, "kind": "click_cell", "names": ["q1_0001", "q1_0101", "q1_0201"]},
            {"t": 2.0, "kind": "wheel_down", "x": 640, "y": 200}]


def scenario_events(name, target):
    x, y = target
    start = 8.0  # the overview flight has settled
    press = lambda index, down, t, dx=0, dy=0: {"t": t, "kind": "button", "x": x + dx, "y": y + dy, "index": index, "pressed": True, "down": down}
    release = lambda index, down, t, dx=0, dy=0: {"t": t, "kind": "button", "x": x + dx, "y": y + dy, "index": index, "pressed": False, "down": down}
    move = lambda down, t, dx, dy, rx, ry: {"t": t, "kind": "motion", "x": x + dx, "y": y + dy, "rx": rx, "ry": ry, "down": down}
    events = select_and_zoom_out() + [move([], start - 0.5, 0, 0, 0, 0)]
    if name == "click":
        events += [press(RIGHT, [RIGHT], start), release(RIGHT, [], start + 0.2)]
    elif name == "drag":
        events += [press(RIGHT, [RIGHT], start), move([RIGHT], start + 0.2, 40, 0, 40, 0), move([RIGHT], start + 0.4, 80, 0, 40, 0),
                   release(RIGHT, [], start + 0.6, 80, 0)]
    elif name in CHORDS:
        # Two buttons without any pointer travel (the hard case: only the press order tells a click from a chord).
        first, second = CHORDS[name]
        events += [press(first, [first], start), press(second, [first, second], start + 0.2),
                   release(second, [first], start + 0.4), release(first, [], start + 0.6)]
    return events


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticRightClickOrderRuntime(unittest.TestCase):
    def launch(self, name, events, both_buttons, alternate=False, right_scroll=False):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-right-click-"))
        script, report = directory / "driver.gd", directory / "report.json"
        script.write_text(DRIVER.replace("@EVENTS@", json.dumps(json.dumps(events))).replace("@OUT@", directory.as_posix()), encoding="utf-8")
        settings = directory / "settings.txt"
        settings.write_text("eawr-settings 1\n" + ("gameplay.both_buttons_rotate=1\n" if both_buttons else "")
                            + f"gameplay.alternate_mouse={int(alternate)}\n"
                            + f"gameplay.right_button_scroll={int(right_scroll)}\n", encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(script), "--",
            "--eawr-galactic", "synthetic", "--eawr-galactic-hud-fixture", "fleet-drag",
            "--eawr-galactic-focus", "101", "--eawr-galactic-flight-ms", "750",
            "--eawr-game-root", support.GAME_ROOT, "--eawr-report", str(report), "--eawr-settings-file", str(settings)],
            cwd=support.ROOT, capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        data["driver"] = json.loads((directory / "driver.json").read_text(encoding="utf-8"))
        out = pathlib.Path(os.environ.get("EAWR_MOUSE_OPTIONS_OUT") or support.ROOT / "out" / "mouse-options-9286") / ("order-" + name)
        out.mkdir(parents=True, exist_ok=True)
        for kept in ("end.png", "viewer.log", "settings.txt", "report.json", "driver.json"):
            if (directory / kept).exists():
                (out / kept).write_bytes((directory / kept).read_bytes())
        return data

    @classmethod
    def overview_target(cls, test):
        """Where planet 102 draws once the fleet is selected and the camera is back in the overview (the probe run's own camera)."""
        data = test.launch("probe", select_and_zoom_out() + [{"t": 8.0, "kind": "motion", "x": 640, "y": 300, "rx": 0, "ry": 0, "down": []}], False)
        planet = next(row for row in data["planets"] if row["id"] == 102)
        return data, drag_support.GalacticFleetDragRuntime.project(data["camera"], planet["position"])

    def run_scenario(self, name, both_buttons, alternate=False, right_scroll=False):
        if not hasattr(type(self), "_probe"):
            type(self)._probe = self.overview_target(self)
        probe, target = type(self)._probe
        self.assertEqual(probe["fleet_hud"]["selected_fleet"], 601, probe["driver"])
        self.assertTrue(0 < target[0] < 1280 and 0 < target[1] < 720, target)
        label = f"{name}-alt{int(alternate)}-scroll{int(right_scroll)}"
        data = self.launch(label, scenario_events(name, target), both_buttons, alternate, right_scroll)
        if name == "drag":
            self.assertEqual(data["fleet_hud"]["selected_fleet"], 601, data["driver"])
        data["probe_camera"] = probe["camera"]
        return data

    def orders(self, data):
        return data["live_session"]["submitted_orders"]

    def test_a_plain_right_click_orders_the_fleet(self):
        data = self.run_scenario("click", False, alternate=False, right_scroll=False)
        self.assertEqual(self.orders(data), 1, data["driver"])
        moved = next(row for row in data["fleets"] if row["fleet"] == 601)
        self.assertTrue((moved["transit"] and moved["destination"] == 102) or moved["planet"] == 102, moved)

    def test_a_plain_right_click_orders_with_both_buttons_rotate_on(self):
        self.assertEqual(self.orders(self.run_scenario("click", True)), 1)

    def test_default_right_drag_does_not_scroll_or_order(self):
        data = self.run_scenario("drag", False)
        self.assertEqual(self.orders(data), 0)
        self.assertEqual(data["camera"]["eye"], data["probe_camera"]["eye"], "the default right drag leaves the overview still")

    def test_right_drag_scrolls_when_enabled_or_using_alternate_controls(self):
        for alternate, right_scroll in ((False, True), (True, False), (True, True)):
            with self.subTest(alternate=alternate, right_scroll=right_scroll):
                data = self.run_scenario("drag", False, alternate, right_scroll)
                self.assertEqual(self.orders(data), 0)
                self.assertNotEqual(data["camera"]["eye"], data["probe_camera"]["eye"])

    def test_two_buttons_never_order_with_the_switch_off(self):
        for name in CHORDS:
            with self.subTest(name):
                self.assertEqual(self.orders(self.run_scenario(name, False)), 0, name)

    def test_two_buttons_never_order_with_the_switch_on(self):
        for name in CHORDS:
            with self.subTest(name):
                self.assertEqual(self.orders(self.run_scenario(name, True)), 0, name)

    def test_both_buttons_rotate_is_inactive_on_the_galaxy(self):
        # PW 12-04: the galaxy keeps main's camera at every switch setting; the chord does not turn the view.
        data = self.run_scenario("right_then_left", True)
        self.assertEqual(data["camera"]["eye"], data["probe_camera"]["eye"], "no turn, no scroll from a motionless chord")


if __name__ == "__main__":
    unittest.main(verbosity=2)
