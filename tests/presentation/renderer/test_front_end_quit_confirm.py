"""#8284: Escape on the main menu asks TEXT_QUIT_SURE (Yes / No) instead of quitting at once.

Real interactive windows on a GPU rig, driven by an autoload probe that plays Escape and the pointer through
Input.parse_input_event (the path a real event takes) and reads the root viewport back for each of the four
states: the dialog as it opens, the hovered button, the pressed button and the menu after No. The probe then
checks a second Escape closes the dialog, and the run ends with Escape and Yes: the viewer must quit cleanly.
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[3]

PROBE = '''extends Node
# Stages: wait for the main menu, Esc (dialog), pictures, No, Esc + Esc (cancel), Esc + Yes (quit).
var out := OS.get_environment("EAWR_QC_PROBE")
var stage := 0
var stage_start := 0
var seen_startup := false
var started := 0
var result := {"stages": [], "pictures": []}
var key_up_at := 0
func now() -> int:
    return Time.get_ticks_msec()
func go(next: int) -> void:
    stage = next
    stage_start = now()
func startup_layer_present(node: Node) -> bool:
    if node is CanvasLayer and node.get_class() == "CanvasLayer" and node.layer == 100:
        return true
    for child in node.get_children():
        if startup_layer_present(child):
            return true
    return false
func find_box(node: Node) -> Node:
    if node.get_class() == "EawrMessageBox":
        return node
    for child in node.get_children():
        var found := find_box(child)
        if found != null:
            return found
    return null
func buttons_of(node: Node, into: Array) -> void:
    if node.get_class() == "EawrUiButton":
        into.append(node)
    for child in node.get_children():
        buttons_of(child, into)
func box_buttons() -> Array:
    var box := find_box(get_tree().root)
    var found := []
    if box == null or box.is_queued_for_deletion():
        return found
    buttons_of(box, found)
    found.sort_custom(func(a, b): return a.global_position.x < b.global_position.x)
    return found
func box_open() -> bool:
    var box := find_box(get_tree().root)
    return box != null and not box.is_queued_for_deletion()
func centre(button: Control) -> Vector2:
    # The box is fitted to the window with a uniform scale: take the centre through the full transform.
    return button.get_global_transform() * (button.size * 0.5)
func motion(position: Vector2) -> void:
    var event := InputEventMouseMotion.new()
    event.position = position
    event.global_position = position
    Input.parse_input_event(event)
func mouse(position: Vector2, pressed: bool) -> void:
    var event := InputEventMouseButton.new()
    event.position = position
    event.global_position = position
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = pressed
    event.button_mask = MOUSE_BUTTON_MASK_LEFT if pressed else 0
    Input.parse_input_event(event)
func key(pressed: bool) -> void:
    var event := InputEventKey.new()
    event.keycode = KEY_ESCAPE
    event.physical_keycode = KEY_ESCAPE
    event.pressed = pressed
    Input.parse_input_event(event)
func press_escape() -> void:
    key(true)
    key_up_at = now() + 150
func picture(label: String) -> void:
    var image := get_viewport().get_texture().get_image()
    var path := out + "-" + label + ".png"
    image.save_png(path)
    result["pictures"].append({"label": label, "path": path, "size": [image.get_width(), image.get_height()]})
func note(name: String, value) -> void:
    result["stages"].append({"stage": name, "value": value, "ms": now() - started})
func save() -> void:
    result["window"] = [get_window().size.x, get_window().size.y]
    result["viewport"] = [get_viewport().get_visible_rect().size.x, get_viewport().get_visible_rect().size.y]
    var file := FileAccess.open(out + ".json", FileAccess.WRITE)
    file.store_string(JSON.stringify(result))
    file.close()
func _process(_delta: float) -> void:
    if started == 0:
        started = now()
        stage_start = started
    if key_up_at != 0 and now() >= key_up_at:
        key_up_at = 0
        key(false)
    var elapsed := now() - stage_start
    match stage:
        0:
            var present := startup_layer_present(get_tree().root)
            if present:
                seen_startup = true
            # The startup movies, then the two-second fade-up; a menu without movies settles after 20 s.
            if not present and ((seen_startup and elapsed > 1000) or now() - started > 20000):
                go(1)
        1:
            if elapsed > 4500:
                motion(Vector2(4, 4))
                go(2)
        2:
            if elapsed > 500:
                note("menu_before_escape", box_open())
                press_escape()
                go(3)
        3:
            if elapsed > 1500:
                note("dialog_open_after_escape", box_open())
                var buttons := box_buttons()
                note("button_count", buttons.size())
                picture("1-dialog-default")
                go(4)
        4:
            var buttons := box_buttons()
            if buttons.size() == 2:
                var box := find_box(get_tree().root)
                var frame: Control = null
                for child in box.get_children():
                    for sub in child.get_children():
                        if sub is Control:
                            frame = sub
                if frame != null:
                    var mid: Vector2 = frame.get_global_transform() * (frame.size * 0.5)
                    note("frame_centre", [mid.x, mid.y])
                note("button_centres", [centre(buttons[0]).x, centre(buttons[0]).y, centre(buttons[1]).x, centre(buttons[1]).y])
                motion(centre(buttons[0]))
                go(5)
            elif elapsed > 3000:
                go(99)
        5:
            if elapsed > 900:
                picture("2-hover-yes")
                var buttons := box_buttons()
                motion(centre(buttons[1]))
                go(6)
        6:
            if elapsed > 700:
                var buttons := box_buttons()
                mouse(centre(buttons[1]), true)
                go(7)
        7:
            if elapsed > 700:
                picture("3-pressed-no")
                var buttons := box_buttons()
                mouse(centre(buttons[1]), false)
                go(8)
        8:
            if elapsed > 1500:
                motion(Vector2(4, 4))
                note("dialog_open_after_no", box_open())
                go(9)
        9:
            if elapsed > 700:
                picture("4-menu-after-no")
                press_escape()
                go(10)
        10:
            if elapsed > 1200:
                note("dialog_open_after_second_escape_open", box_open())
                press_escape()
                go(11)
        11:
            if elapsed > 1200:
                note("dialog_open_after_escape_cancel", box_open())
                press_escape()
                go(12)
        12:
            if elapsed > 1200:
                note("dialog_open_before_yes", box_open())
                var buttons := box_buttons()
                if buttons.size() == 2:
                    motion(centre(buttons[0]))
                    go(13)
                else:
                    go(99)
        13:
            if elapsed > 500:
                result["ready_for_yes"] = true
                save()
                var buttons := box_buttons()
                mouse(centre(buttons[0]), true)
                go(14)
        14:
            if elapsed > 200:
                var buttons := box_buttons()
                if buttons.size() == 2:
                    mouse(centre(buttons[0]), false)
                go(15)
        99:
            note("failed", true)
            result["ready_for_yes"] = false
            save()
            go(100)
'''


def _wait_for(path, proc, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline and proc.poll() is None and not path.exists():
        time.sleep(.2)
    return path.exists()


@unittest.skipUnless(os.name == "nt" and os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST")
                     and os.environ.get("EAWR_EAW_GAME_ROOT"), "requires a GPU rig with the installed game")
class MainMenuQuitConfirmGpu(unittest.TestCase):
    def run_menu(self, name, width, height, mod_root=None):
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from window_close import close_windows_of
        output = Path(tempfile.mkdtemp(prefix="quit-confirm-"))
        project = output / "project"
        shutil.copytree(ROOT / "apps/viewer/project", project)
        (project / "quit_probe.gd").write_text(PROBE, encoding="utf-8")
        with (project / "project.godot").open("a", encoding="utf-8") as config:
            config.write('\n[autoload]\nQuitProbe="*res://quit_probe.gd"\n')
        prefix = output / name
        command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(project), "--windowed",
                   "--resolution", f"{width}x{height}", "--log-file", str(prefix) + ".engine.log", "--",
                   "--eawr-front-end", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
                   "--eawr-report", str(prefix) + ".report.json"]
        if mod_root:
            command.extend(("--eawr-mod-root", mod_root))
        env = dict(os.environ, EAWR_QC_PROBE=str(prefix))
        log_path = Path(str(prefix) + ".log")
        with open(log_path, "w", encoding="utf-8") as log:
            proc = subprocess.Popen(command, cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
            try:
                result_path = Path(str(prefix) + ".json")
                self.assertTrue(_wait_for(result_path, proc, 240), name + ": probe result missing")
                info = json.loads(result_path.read_text(encoding="utf-8"))
                # The last gesture of the probe is Escape then Yes: the viewer ends by itself.
                try:
                    code = proc.wait(timeout=60)
                except subprocess.TimeoutExpired:
                    code = None
            finally:
                close_windows_of(proc.pid)
                try:
                    proc.wait(timeout=30)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
        text = log_path.read_text(encoding="utf-8", errors="replace")
        print(f"EAWR quit confirm {name} requested {width}x{height}: {json.dumps(info)}")
        return info, text, code

    def check(self, name, width, height, mod_root=None):
        info, text, code = self.run_menu(name, width, height, mod_root)
        stages = {item["stage"]: item["value"] for item in info["stages"]}
        self.assertTrue(info.get("ready_for_yes"), (name, info))
        self.assertEqual(info["window"], info["viewport"], info)
        self.assertEqual(info["window"][0] * height, info["window"][1] * width, info)  # the requested shape
        self.assertEqual(stages["menu_before_escape"], False, info)
        # Escape opens the dialog and does not quit.
        self.assertEqual(stages["dialog_open_after_escape"], True, info)
        self.assertEqual(stages["button_count"], 2, info)
        # The box is centred in the window (letterboxed like the menus), not in a corner of it.
        self.assertAlmostEqual(stages["frame_centre"][0], width / 2, delta=3, msg=info)
        self.assertAlmostEqual(stages["frame_centre"][1], height / 2, delta=3, msg=info)
        centres = stages["button_centres"]
        self.assertLess(centres[0], centres[2], info)  # Yes left of No
        self.assertEqual(stages["dialog_open_after_no"], False, info)
        self.assertEqual(stages["dialog_open_after_second_escape_open"], True, info)
        self.assertEqual(stages["dialog_open_after_escape_cancel"], False, info)
        self.assertEqual(stages["dialog_open_before_yes"], True, info)
        # One quit only: the dialog opened three times, No and the second Escape cancelled, Yes quit.
        self.assertEqual(text.count("EAWR front end quit confirmation opened"), 3, text[-4000:])
        self.assertEqual(text.count("EAWR front end quit cancelled"), 2, text[-4000:])
        self.assertEqual(text.count("EAWR front end quit confirmed"), 1, text[-4000:])
        self.assertIn("EAWR front end quit", text)
        self.assertLess(text.index("EAWR front end quit cancelled"), text.index("EAWR front end quit confirmed"))
        self.assertEqual(code, 0, text[-4000:])
        sizes = [tuple(item["size"]) for item in info["pictures"]]
        self.assertEqual(len(sizes), 4, info)
        self.assertTrue(all(size == tuple(info["window"]) for size in sizes), info)
        for item in info["pictures"]:
            self.assertGreater(Path(item["path"]).stat().st_size, 10000, item)

    def test_stock_16_9(self):
        self.check("stock-1600x900", 1600, 900)

    def test_stock_21_9(self):
        self.check("stock-1680x720", 1680, 720)

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_ROOT"), "requires the Remake mod")
    def test_remake_16_9(self):
        self.check("remake-1600x900", 1600, 900, os.environ["EAWR_REMAKE_MOD_ROOT"])


if __name__ == "__main__":
    unittest.main()
