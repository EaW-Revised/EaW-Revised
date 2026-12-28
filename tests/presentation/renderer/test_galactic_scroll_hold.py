"""#5990: the galactic right-button scroll holds the cursor from its press point and measures the drag by position."""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
SOURCE = (ROOT / "apps/viewer/src/galactic/galactic_mode.cpp").read_text(encoding="utf-8")
HANDOFF = (ROOT / "apps/viewer/src/galactic/galactic_handoff.cpp").read_text(encoding="utf-8")
STATE = (ROOT / "apps/viewer/src/galactic/galactic_mode_internal.hpp").read_text(encoding="utf-8")


class GalacticScrollHold(unittest.TestCase):
    def test_no_per_event_warp_or_echo_filter(self):
        # A per-event warp to the pre-move point and its echo filter break when Godot merges the echo with real motion.
        self.assertNotIn("pointer_warp", SOURCE)
        self.assertNotIn("pointer_warp", STATE)
        self.assertNotIn("warp_mouse(old_position)", SOURCE)

    def test_hold_starts_on_press_and_measures_by_position(self):
        self.assertIn("PointerHold scroll_hold;", STATE)
        self.assertIn("state.scroll_hold.begin(press.x, press.y)", SOURCE)
        self.assertIn("state.scroll_hold.delta(position.x, position.y)", SOURCE)

    def test_one_warp_per_frame_and_feed_off_releases(self):
        self.assertEqual(SOURCE.count("warp_mouse("), 1)
        self.assertIn("HoldStep::release", SOURCE)
        self.assertIn("HoldStep::warp", SOURCE)
        # Edge scroll is off only for a live scroll: a hold left behind by a path that cleared `scrolling` must not stop it.
        self.assertIn("(state.scrolling || state.orbiting) && state.scroll_hold.active()", SOURCE)

    def test_hold_only_where_the_warp_works_and_ends_at_the_battle_handoff(self):
        self.assertIn("::eawr::viewer::camera_input::pointer_hold_supported);", SOURCE)
        self.assertGreaterEqual(HANDOFF.count("scroll_hold.end()"), 2)

    # #5990 gaps: the middle drag is held and pans like the right drag, Ctrl switches it to tilt and yaw.
    def test_middle_drag_shares_the_hold(self):
        self.assertIn("if (index == MOUSE_BUTTON_RIGHT || index == MOUSE_BUTTON_MIDDLE) {", SOURCE)
        self.assertIn("(state.scrolling || state.orbiting) && state.scroll_hold.active()", SOURCE)
        self.assertIn("state.orbiting = state.map_input.held_rotate = false;", SOURCE)
        self.assertIn("!drag_held", SOURCE)

    def test_plain_middle_pans_and_ctrl_tilts_from_the_held_delta(self):
        motion = SOURCE[SOURCE.index("InputEventMouseMotion>(event.ptr())"):SOURCE.index("void GalacticMode::cancel_input()")]
        self.assertIn("state.scroll_hold.delta(position.x, position.y)", motion)
        self.assertNotIn("move = motion->get_relative()", motion)
        self.assertIn("flight.tilt(fy)", motion)
        self.assertIn("flight.right_drag(*state.galaxy, fx, fy, true, false)", motion)

    def test_cursor_tracks_middle_hold_ctrl_release_and_handoff(self):
        process = SOURCE[SOURCE.index("GalacticMode::process("):SOURCE.index("void GalacticMode::cancel_input()")]
        self.assertIn("cursor.camera_pan = state.scrolling || (state.orbiting && !ctrl);", process)
        self.assertIn("cursor.camera_rotate = state.orbiting && ctrl;", process)
        self.assertIn('state.mouse_cursor->update(state.ping_gate.armed ? "POINTER_PLACE_BEACON" : ui::battle_cursor(cursor), delta);', process)
        self.assertIn("state.orbiting = state.map_input.held_rotate = false;", process)
        self.assertIn("state.scrolling = state.map_input.held_scroll = false;", process)
        self.assertIn("state.mouse_cursor->suspend();", process)
        self.assertGreaterEqual(HANDOFF.count("mouse_cursor->suspend()"), 2)
        motion = SOURCE[SOURCE.index("InputEventMouseMotion>(event.ptr())"):SOURCE.index("void GalacticMode::cancel_input()")]
        self.assertIn("flight.right_drag(*state.galaxy, fx, -fy, true, motion->is_ctrl_pressed())", motion)

    # #6022: absolute scrolling off leaves the pointer free on a plain drag; Ctrl holds it, also when pressed mid-drag.
    def test_absolute_scrolling_off_frees_a_plain_drag(self):
        self.assertIn("return !saved || saved->gameplay.absolute_scrolling;", SOURCE)
        press = SOURCE[SOURCE.index("InputEventMouseButton>(event.ptr())"):SOURCE.index("InputEventMouseMotion>(event.ptr())")]
        self.assertIn("camera_input::drag_holds_pointer(absolute_scrolling(),", press)
        self.assertIn("state.orbiting && !state.scrolling && button->is_ctrl_pressed())", press)
        motion = SOURCE[SOURCE.index("InputEventMouseMotion>(event.ptr())"):SOURCE.index("void GalacticMode::cancel_input()")]
        self.assertLess(motion.index("state.scroll_hold.delta("), motion.index("camera_input::drag_hold_update(absolute_scrolling(),"))
        self.assertIn("state.orbiting && !state.scrolling && motion->is_ctrl_pressed(), state.scroll_hold.active(),", motion)

    def test_stale_hold_and_overview_only_go_through_the_tested_step(self):
        self.assertEqual(SOURCE.count("camera_input::drag_hold_step("), 2)  # process() and the button handler
        self.assertIn("flight.state() == galactic_view::CameraState::overview,", SOURCE)
        self.assertNotIn("if (!state.scrolling && !state.orbiting) state.scroll_hold.end();", SOURCE)

    def test_live_marker_does_not_intercept_planet_selection(self):
        ping = (ROOT / "apps/viewer/src/galactic/galactic_ping.cpp").read_text(encoding="utf-8")
        marker, arrows = ping.split("for (const auto& arrow : presentation::ui::stack_ping_arrows", 1)
        self.assertNotIn("ping_hits.push_back", marker)
        self.assertEqual(arrows.count("ping_hits.push_back"), 1)
        input_path = SOURCE[SOURCE.index("if (index == MOUSE_BUTTON_LEFT && !state.ping_gate.armed)"):]
        self.assertLess(input_path.index("state.place_ping(position, picked)"),
                        input_path.index("state.map_input.world_select(planets, picked->id"))

    def test_escape_drops_an_armed_ping_before_the_game_menu(self):
        input_path = SOURCE[SOURCE.index("void GalacticMode::input("):]
        self.assertLess(input_path.index("if (state.ping_gate.armed && !state.tactical"),
                        input_path.index("state.save_controls->input(event)"))

    def test_offscreen_arrow_hit_focuses_camera(self):
        ping = (ROOT / "apps/viewer/src/galactic/galactic_ping.cpp").read_text(encoding="utf-8")
        arrows = ping.split("for (const auto& arrow : presentation::ui::stack_ping_arrows", 1)[1]
        self.assertIn("ping_arrow_hit_extent * scale", arrows)
        self.assertIn("ping_hits.push_back({Rect2(centre", arrows)
        input_path = SOURCE[SOURCE.index("if (index == MOUSE_BUTTON_LEFT && !state.ping_gate.armed)"):]
        focus = input_path[:input_path.index("const auto* picked =")]
        self.assertIn("entry.rect.has_point(position)", focus)
        self.assertIn("flight.position(hit->point)", focus)
        self.assertIn("state.apply_camera()", focus)
        self.assertIn("return;", focus)

    def test_loading_phase_and_radar_end_the_shared_hold(self):
        self.assertEqual(HANDOFF.count("scroll_hold.end()"), 3)
        radar = (ROOT / "apps/viewer/src/galactic/galactic_radar_hud.cpp").read_text(encoding="utf-8")
        self.assertIn("if (!scrolling && !orbiting) scroll_hold.end();", radar)


@unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT")
                     and os.environ.get("EAWR_GODOT_EXECUTABLE"), "requires GPU viewer and installed FoC")
class GalacticPingClickRuntime(unittest.TestCase):
    def run_click(self, mode, arrow=None):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-ping-click-"))
        report, driver = directory / "report.json", directory / "driver.gd"
        script = '''extends SceneTree
var elapsed = 0.0
var done = {}
var mode = MODE
var arrow = ARROW
var output = OUTPUT
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func key(code, down):
    var event = InputEventKey.new()
    event.keycode = code
    event.pressed = down
    Input.parse_input_event(event)
func button(point, index, down):
    var event = InputEventMouseButton.new()
    event.button_index = index
    event.position = point
    event.global_position = point
    event.pressed = down
    Input.parse_input_event(event)
func click(point):
    button(point, MOUSE_BUTTON_LEFT, true)
    button(point, MOUSE_BUTTON_LEFT, false)
func once(name, at):
    if elapsed < at or done.has(name): return false
    done[name] = true
    return true
func _process(delta):
    elapsed += delta
    if once("navigate", 35.0):
        key(KEY_PAGEUP, true); key(KEY_PAGEUP, false)
        key(KEY_PAGEDOWN, true); key(KEY_PAGEDOWN, false)
    if once("arm", 36.0): key(KEY_B, true); key(KEY_B, false)
    if once("armed_frame", 36.1): root.get_texture().get_image().save_png(output + "/armed.png")
    if once("place", 37.0):
        root.get_texture().get_image().save_png(output + "/before.png")
        click(Vector2(700, 135))
    if once("after", 37.2): root.get_texture().get_image().save_png(output + "/after.png")
    if mode == "marker":
        if once("select", 37.5): click(Vector2(700, 135))
        if once("finish", 38.0): finish()
    else:
        if once("pan", 37.8): key(KEY_LEFT, true)
        if once("stop", 42.0): key(KEY_LEFT, false)
        if mode == "arrow" and once("focus", 42.7): click(Vector2(arrow[0], arrow[1]))
        if once("finish", 43.5): finish()
    return false
func finish():
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
'''.replace("MODE", json.dumps(mode)).replace("ARROW", json.dumps(arrow or [0, 0])).replace("OUTPUT", json.dumps(directory.as_posix()))
        driver.write_text(script, encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1600x900", "--borderless", "--render-thread", "separate",
            "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "Sandbox_Equal_Footing_Empire", "--eawr-galactic-ai", "off",
            "--eawr-galactic-dismiss-story", "yes", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
            "--eawr-report", str(report)], cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return json.loads(report.read_text(encoding="utf-8"))

    def test_on_screen_ring_selects_planet(self):
        data = self.run_click("marker")
        self.assertGreater(data["ping_heard_count"], 0, "the ping must have been drawn before the selection")
        self.assertEqual(data["map_input"]["selected"], 12, "clicking the live ring selects Carida")

    def test_off_screen_arrow_focuses_camera(self):
        probe = self.run_click("probe")
        self.assertGreater(probe["ping_heard_count"], 0)
        self.assertEqual(len(probe["ping_arrow_hits"]), 1, probe["ping_arrow_hits"])
        x, y, width, height = probe["ping_arrow_hits"][0]["rect"]
        focused = self.run_click("arrow", [x + width / 2, y + height / 2])
        self.assertNotEqual(focused["camera"]["target"], probe["camera"]["target"], "arrow click moves the camera")
        self.assertEqual(focused["map_input"]["selected"], probe["map_input"]["selected"], "arrow click does not select")


if __name__ == "__main__":
    unittest.main()
