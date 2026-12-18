"""HCB-66 (legacy #10766): the help and story-arc buttons beside the clock answer on the whole of their drawn art.

Each run scans the pointer over both buttons (which control it lands on, per pixel), then clicks the centre and the edges
of each. Pictures with the hover highlight go to EAWR_TIME_PANEL_OUT, else beside the run's log.
"""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

from tests.presentation.renderer import test_viewer_galactic_command_bar_runtime as support

BUTTONS = ("b_story_arc_g", "b_droid_help")

DRIVER = '''extends SceneTree
var out_dir = %(out)s
var prefix = %(prefix)s
var names = JSON.parse_string(%(names)s)
var log = {"art": {}, "scan": [], "clicks": [], "presses": {}}
var away = Vector2(2, 2)
var held
func _initialize(): call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
    call_deferred("_run")
func frames(count):
    for i in count: await process_frame
func motion(position):
    var event = InputEventMouseMotion.new()
    event.position = position
    event.global_position = position
    root.push_input(event, true)
func press(position, down):
    var event = InputEventMouseButton.new()
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = down
    event.position = position
    event.global_position = position
    event.button_mask = MOUSE_BUTTON_MASK_LEFT if down else 0
    root.push_input(event, true)
func owner_at(position):
    motion(position)
    var control = root.gui_get_hovered_control()
    return "" if control == null else str(control.name)
func escape():
    for down in [true, false]:
        var event = InputEventKey.new()
        event.keycode = KEY_ESCAPE
        event.physical_keycode = KEY_ESCAPE
        event.pressed = down
        Input.parse_input_event(event)
        await frames(3)
func shot(label, area):
    await frames(4)
    await RenderingServer.frame_post_draw
    var image = root.get_texture().get_image()
    var crop = image.get_region(Rect2i(area.intersection(Rect2(Vector2(), Vector2(image.get_size())))))
    crop.resize(crop.get_width() * 4, crop.get_height() * 4, Image.INTERPOLATE_NEAREST)
    crop.save_png(out_dir + "/" + prefix + "-" + label + ".png")
func finish():
    var file = FileAccess.open(%(log)s, FileAccess.WRITE)
    file.store_string(JSON.stringify(log))
    file.close()
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
func _run():
    var nodes = {}
    for i in 900:
        await process_frame
        for name in names:
            var node = root.find_child(name, true, false)
            if node != null and node.is_visible_in_tree(): nodes[name] = node
        if nodes.size() == names.size() and i > 240: break
    if nodes.size() != names.size():
        finish()
        return
    # The game sets a button's disabled flag again when its goals change; hold both enabled so a press is countable.
    var script = GDScript.new()
    script.source_code = "extends Node\\nvar targets = []\\nfunc _process(_delta):\\n\\tfor t in targets:\\n\\t\\tif t.disabled: t.disabled = false\\n"
    script.reload()
    held = Node.new()
    held.set_script(script)
    held.process_priority = 100000
    held.set("targets", nodes.values())
    root.add_child(held)
    await frames(4)
    var area = nodes[names[0]].get_global_rect()
    for name in names:
        var rect = nodes[name].get_global_rect()
        area = area.merge(rect)
        log["art"][name] = [rect.position.x, rect.position.y, rect.size.x, rect.size.y]
        log["presses"][name] = 0
        nodes[name].button_down.connect(func(): log["presses"][name] += 1)
    var scan = area.grow(area.size.y)
    for y in range(int(scan.position.y), int(scan.end.y)):
        for x in range(int(scan.position.x), int(scan.end.x)):
            var owner = owner_at(Vector2(x + 0.5, y + 0.5))
            if owner in names: log["scan"].append([x, y, names.find(owner)])
    var view = area.grow(area.size.y * 0.4)
    log["viewport"] = [root.size.x, root.size.y]
    motion(away)
    await shot("away", view)
    # Help first: its page closes with Escape. A point is the fraction of the drawn art.
    for name in ["b_droid_help", "b_story_arc_g"]:
        var rect = nodes[name].get_global_rect()
        for spot in [["centre", 0.5, 0.5], ["left", 0.12, 0.5], ["right", 0.88, 0.5], ["top", 0.5, 0.15], ["bottom", 0.5, 0.85]]:
            var at = rect.position + rect.size * Vector2(spot[1], spot[2])
            var owner = owner_at(at)
            if spot[0] in ["centre", "left"]: await shot(name + "-hover-" + spot[0], view)
            var before = log["presses"][name]
            motion(at)
            press(at, true)
            await frames(2)
            press(at, false)
            await frames(6)
            log["clicks"].append({"button": name, "spot": spot[0], "owner": owner, "pressed": log["presses"][name] - before})
            motion(away)
            # Escape closes the window a click opened; with nothing open it would open the game menu over the buttons.
            if owner_at(rect.get_center()) != name: await escape()
            motion(away)
    finish()
'''


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT and os.environ.get("EAWR_GODOT_EXECUTABLE"),
                     "requires the GPU viewer and installed FoC")
class GalacticTimePanelHitRuntime(unittest.TestCase):
    def run_case(self, prefix, campaign, resolution, *extra):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-time-panel-hit-"))
        log, report, driver = directory / "log.json", directory / "report.json", directory / "driver.gd"
        out = os.environ.get("EAWR_TIME_PANEL_OUT") or str(directory)
        pathlib.Path(out).mkdir(parents=True, exist_ok=True)
        driver.write_text(DRIVER % {"out": json.dumps(pathlib.Path(out).as_posix()),
                                    "prefix": json.dumps(prefix), "names": repr(json.dumps(BUTTONS)),
                                    "log": json.dumps(log.as_posix())}, encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", resolution,
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", campaign, "--eawr-game-root", support.GAME_ROOT, "--eawr-galactic-paused", "yes",
            "--eawr-galactic-dismiss-story", "yes", "--eawr-report", str(report), *extra],
            cwd=support.ROOT, capture_output=True, text=True, timeout=600, check=False)
        self.assertTrue(log.is_file() and report.is_file(), result.stdout[-6000:] + result.stderr[-6000:])
        data = json.loads(log.read_text(encoding="utf-8"))
        self.assertEqual(sorted(data["art"]), sorted(BUTTONS), "a button is absent")
        controls = {row["name"]: row for row in json.loads(report.read_text(encoding="utf-8"))["command_bar"]["controls"]}
        owners = {(x, y): BUTTONS[index] for x, y, index in data["scan"]}
        measured = {}
        for name in BUTTONS:
            mine = [point for point, owner in owners.items() if owner == name]
            self.assertTrue(mine, name + " takes no pointer")
            left, top = min(x for x, _ in mine), min(y for _, y in mine)
            measured[name] = {"art": data["art"][name], "mesh_bounds": controls[name]["hit_rect"],
                              "live_bounds": [left, top, max(x for x, _ in mine) + 1 - left, max(y for _, y in mine) + 1 - top]}
        summary = {"viewport": data["viewport"], "measured": measured, "clicks": data["clicks"]}
        print(prefix, json.dumps(summary))
        (pathlib.Path(out) / (prefix + "-measure.json")).write_text(json.dumps(summary), encoding="utf-8")
        for name in BUTTONS:
            art, hit = measured[name]["art"], measured[name]["mesh_bounds"]
            # Every pixel that is both drawn and inside the mesh rectangle is this button's (2 px in from the edges).
            x0, y0 = max(art[0], hit[0]) + 2, max(art[1], hit[1]) + 2
            x1, y1 = min(art[0] + art[2], hit[0] + hit[2]) - 2, min(art[1] + art[3], hit[1] + hit[3]) - 2
            wrong = [(x, y, owners.get((x, y))) for y in range(int(y0) + 1, int(y1)) for x in range(int(x0) + 1, int(x1))
                     if owners.get((x, y)) != name]
            self.assertFalse(wrong, (name, len(wrong), wrong[:5], measured))
        # The story-arc mesh overlaps no other mesh, so all of it answers (the help rectangle used to take its left part).
        x, y, width, height = measured["b_story_arc_g"]["mesh_bounds"]
        stolen = [(px, py, owners.get((px, py))) for py in range(int(y) + 1, int(y + height) - 1)
                  for px in range(int(x) + 1, int(x + width) - 1) if owners.get((px, py)) != "b_story_arc_g"]
        self.assertFalse(stolen, (len(stolen), stolen[:5], measured))
        for click in data["clicks"]:
            self.assertEqual((click["owner"], click["pressed"]), (click["button"], 1), (click, measured))

    def test_stock(self):
        for resolution in ("1920x1080", "1280x720"):
            with self.subTest(resolution=resolution):
                self.run_case("stock-" + resolution, "Sandbox_Equal_Footing_Empire", resolution)

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_ROOT"), "requires the Remake mod")
    def test_remake(self):
        for resolution in ("1920x1080", "1280x720"):
            with self.subTest(resolution=resolution):
                self.run_case("remake-" + resolution, "GC_Standard_Web_Way_Rebel", resolution,
                              "--eawr-mod-root", os.environ["EAWR_REMAKE_MOD_ROOT"])


if __name__ == "__main__":
    unittest.main()
