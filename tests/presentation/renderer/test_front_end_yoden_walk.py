"""#10811: Yoden (workshop 2519672553) from the menu to a started galactic conquest and a started skirmish, with real pointer
clicks. Skips where the mod is not installed beside the host's mod root.

    pwsh tools/rig/Invoke-RigSuite.ps1 -Suite tests/presentation/renderer/test_front_end_yoden_walk.py -ModId 2519672553 -Machine <host>
"""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]

DRIVER = '''extends SceneTree
var clock = 0.0
var next_at = 10.0
var waited_since = 10.0
var instance
var step = 0
var shots = 0
var last_shot = 0.0
var queue = []
var homed = false
func _initialize(): call_deferred("_start")
func _start():
    var walk = OS.get_environment("EAWR_WALK")
    queue = [["IDC_MAIN_MENU_SINGLE_PLAYER_GAMES"], ["IDC_NEW_CAMPAIGN_BUTTON", "hover"]]
    if walk == "gc":
        queue += [["IDC_CUSTOM_CAMPAIGN_BUTTON"], ["IDC_STAGING_MAP_LIST", "row"], ["IDC_PLAY_BUTTON"], ["GalacticPlanetUi", "arrive"]]
    else:
        queue += [["IDC_SKIRMISH_GAMES_BUTTON"], ["IDC_SKIRMISH_START_GAME_BUTTON"], ["EawrTacticalHud", "arrive"]]
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func shot(tag):
    var image = root.get_viewport().get_texture().get_image()
    if image == null or shots >= 40: return
    image.save_png(OS.get_environment("EAWR_WALK_OUT") + "/" + str(shots).pad_zeros(2) + "_" + tag + ".png")
    shots += 1
func shown(name):
    for node in root.find_children(name, "", true, false):
        if node is Control and node.is_visible_in_tree(): return node
        if node is CanvasLayer and node.visible: return node
    return null
func mouse(at, pressed):
    if pressed == null:
        var move = InputEventMouseMotion.new()
        move.position = at
        move.global_position = at
        root.push_input(move, true)
        return
    var event = InputEventMouseButton.new()
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = pressed
    event.position = at
    event.global_position = at
    root.push_input(event, true)
func _process(delta):
    clock += delta
    if clock - last_shot > 30.0:
        last_shot = clock
        shot("t" + str(int(clock)))
    if clock < next_at: return false
    if queue.is_empty():
        # #10918: a rig desktop has no readable pointer, so the map edge-scrolls away from the home planet while the walk
        # waits. Press Home (CAMERA_HOME) just before the last picture, so it shows the home planet.
        if OS.get_environment("EAWR_WALK") == "gc" and not homed:
            for pressed in [true, false]:
                var key = InputEventKey.new()
                key.keycode = KEY_HOME
                key.physical_keycode = KEY_HOME
                key.pressed = pressed
                root.push_input(key, true)
            homed = true
            next_at = clock + 0.2
            return false
        shot("end")
        print("EAWR-WALK done")
        quit(0)
        return true
    var entry = queue[0]
    var kind = entry[1] if entry.size() > 1 else "click"
    var node = shown(entry[0])
    if node == null:
        if clock - waited_since > (600.0 if kind == "arrive" else 180.0):
            shot("missing")
            print("EAWR-WALK missing ", entry[0])
            quit(1)
            return true
        return false
    if kind == "arrive":
        print("EAWR-WALK arrived ", entry[0], " at ", int(clock))
        queue.pop_front()
        next_at = clock + 45.0
        waited_since = next_at
        return false
    var at = node.get_global_transform_with_canvas() * (node.size / 2.0)
    if kind == "row":
        if node.item_count == 0: return false
        print("EAWR-WALK rows ", node.item_count, " first=", node.get_item_text(0))
        var rect = node.get_item_rect(0, true)
        at = node.get_global_transform_with_canvas() * rect.get_center()
    if step == 0:
        shot("before_" + entry[0])
        mouse(at, null)
        step = 1
        next_at = clock + 0.5
    elif kind == "hover":
        step = 0
        queue.pop_front()
    elif step == 1:
        mouse(at, true)
        step = 2
        next_at = clock + 0.2
    else:
        mouse(at, false)
        print("EAWR-WALK clicked ", entry[0], " at ", int(clock))
        step = 0
        queue.pop_front()
        next_at = clock + 5.0
        waited_since = next_at
    return false
'''


@unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_REMAKE_MOD_ROOT"), "needs a mod host")
class YodenWalk(unittest.TestCase):
    def walk(self, name):
        mod = Path(os.environ["EAWR_REMAKE_MOD_ROOT"]).parent / "2519672553"
        if not mod.is_dir():
            self.skipTest("the Yoden workshop item is not on this host")
        output = Path(tempfile.mkdtemp(prefix="eawr-yoden-" + name + "-"))
        (output / "driver.gd").write_text(DRIVER, encoding="utf-8")
        log = output / "walk.log"
        with log.open("w", encoding="utf-8") as stream:
            try:
                code = subprocess.run(
                    [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720", "--path", str(ROOT / "apps/viewer/project"),
                     "--script", str(output / "driver.gd"), "--", "--eawr-front-end", "--eawr-attract", "off", "--eawr-audio", "off",
                     "--eawr-skip-intros", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"], "--eawr-mod-root", str(mod)],
                    cwd=ROOT, stdout=stream, stderr=subprocess.STDOUT, timeout=1500,
                    env=dict(os.environ, EAWR_WALK=name, EAWR_WALK_OUT=str(output))).returncode
            except subprocess.TimeoutExpired:
                code = "timeout"
        text = log.read_text(encoding="utf-8", errors="replace")
        keep = [line for line in text.splitlines() if any(k in line for k in ("EAWR-WALK", "ERROR", "rror:", "fail", "refus", "EAWR front end", "EAWR galactic"))]
        print("\n".join(keep[-80:]))
        print("exit", code, "output", output)
        self.assertIn("EAWR-WALK done", text)

    def test_galactic_conquest(self):
        self.walk("gc")

    def test_skirmish(self):
        self.walk("skirmish")


if __name__ == "__main__":
    unittest.main()
