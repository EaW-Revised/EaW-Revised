"""#10304: hovering a fleet marker in transit opens the fleet card (retail capture: the route line itself shows nothing)."""
import json
import math
import os
import pathlib
import subprocess
import tempfile
import unittest

try:
    from . import test_viewer_planet_hud_runtime as support
except ImportError:
    import test_viewer_planet_hud_runtime as support

TRANSIT_KEY = (1 << 62) | 601  # the card key of fleet 601: above every orbit key (planet << 2 | icon) + 1


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticTransitFleetCardRuntime(unittest.TestCase):
    def run_viewer(self, point=None, seat=3, fixture="fleet-transit"):
        """Runs the paused synthetic overview; with a point it moves the pointer there past the encyclopedia delay and
        captures. Returns the report and the native capture."""
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-transit-card-"))
        report = directory / "report.json"
        driver = directory / "input.gd"
        driver.write_text('''extends SceneTree
var frame = 0
var elapsed = 0.0
var hover_start = -1.0
var point = ''' + ("Vector2(%f, %f)" % tuple(point) if point else "Vector2(-1, -1)") + '''
var capture_path = ''' + json.dumps((directory / "native.png").as_posix()) + '''
func _initialize():
    call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func _process(delta):
    elapsed += delta
    if elapsed < 1.0: return false
    frame += 1
    if frame >= 70 and frame % 20 == 10 and point.x >= 0.0:
        var motion = InputEventMouseMotion.new()
        motion.position = point
        motion.global_position = point
        Input.parse_input_event(motion)
    if frame >= 70 and hover_start < 0.0: hover_start = elapsed
    if frame >= 330 and hover_start >= 0.0 and elapsed - hover_start > 3.0:
        root.get_texture().get_image().save_png(capture_path)
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''', encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "synthetic", "--eawr-galactic-hud-fixture", fixture, "--eawr-galactic-seat", str(seat),
            "--eawr-game-root", support.GAME_ROOT, "--eawr-galactic-paused", "yes",
            "--eawr-report", str(report)], cwd=support.ROOT, capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(result.returncode, 0, data.get("failure") or result.stdout + result.stderr)
        return data, directory / "native.png"

    @staticmethod
    def marker_pixel(data, fleet_id):
        """The marker's screen point, projected through the reported camera (source coordinates are x, z, -y in render space)."""
        camera = data["camera"]
        fleet = next(row for row in data["fleets"] if row["fleet"] == fleet_id and row["transit"])
        def dot(a, b):
            return sum(x * y for x, y in zip(a, b))
        def unit(a):
            length = math.sqrt(dot(a, a))
            return [x / length for x in a]
        forward = unit([a - b for a, b in zip(camera["target"], camera["eye"])])
        right = unit([-forward[2], 0, forward[0]])
        up = [right[1] * forward[2] - right[2] * forward[1], right[2] * forward[0] - right[0] * forward[2],
              right[0] * forward[1] - right[1] * forward[0]]
        focal = camera["height"] / (2 * math.tan(math.radians(camera["vertical_fov"]) / 2))
        source = fleet["position"]
        offset = [a - b for a, b in zip([source[0], source[2], -source[1]], camera["eye"])]
        depth = dot(offset, forward)
        return (camera["width"] / 2 + focal * dot(offset, right) / depth, camera["height"] / 2 - focal * dot(offset, up) / depth)

    def test_own_marker_in_transit_opens_the_fleet_card(self):
        base, _ = self.run_viewer()
        self.assertEqual(base["fleet_hud"]["stack_popup"]["key"], 0)  # normal state: no card without a hover
        point = self.marker_pixel(base, 601)
        data, native = self.run_viewer(point)
        popup = data["fleet_hud"]["stack_popup"]
        self.assertEqual(popup["key"], TRANSIT_KEY, popup)
        shown = popup["popup"]["tooltip"]
        self.assertIsNotNone(shown, popup)
        self.assertTrue(shown["external"])
        self.assertGreater(shown["alpha"], 0)
        self.assertTrue(shown["text"])
        self.assertNotIn("TEXT_", shown["text"])
        # Fleet 601 holds two Star Destroyers and a Death Star (fixture): one cell per type with its count.
        self.assertEqual(sorted(cell["count"] for cell in shown["cells"]), [1, 2])
        self.assertTrue(native.is_file())

    def test_a_point_off_the_marker_and_off_every_icon_shows_no_card(self):
        base, _ = self.run_viewer()
        x, y = self.marker_pixel(base, 601)
        data, _ = self.run_viewer((x + 200, y + 200))
        self.assertEqual(data["fleet_hud"]["stack_popup"]["key"], 0)

    def test_the_route_line_itself_opens_nothing(self):
        base, _ = self.run_viewer()
        source = next(row for row in base["planets"] if row["id"] == 101)
        target = next(row for row in base["planets"] if row["id"] == 102)
        fleet = next(row for row in base["fleets"] if row["fleet"] == 601)
        # A point on the hop line well behind the marker, at a quarter of the way from the source.
        along = [a + (b - a) * 0.02 for a, b in zip(source["position"], target["position"])]
        self.assertNotEqual(along, fleet["position"])
        base["fleets"] = [dict(fleet, position=along)]
        data, _ = self.run_viewer(self.marker_pixel(base, 601))
        self.assertNotEqual(data["fleet_hud"]["stack_popup"]["key"], TRANSIT_KEY)


if __name__ == "__main__":
    unittest.main()
