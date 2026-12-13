"""#9453: the front end's notice boxes and the load-game dialog follow the window like the main-menu quit box.

Source contracts always run: the front end builds every box and dialog it raises with one context whose frame hook
is the menus' letterbox fit, the message box and the load screen call it every frame they are open, and the box
shares its answer storage with the front end instead of keeping a raw pointer to it.

The GPU case drives real interactive windows with an autoload probe that plays the pointer through
Input.parse_input_event: the Load Game dialog from the main menu (its default state, the hovered Cancel button and
the Load button that is disabled until a save is chosen), then the refused-campaign notice box (default, hovered
OK, pressed OK). For every picture it reads the fitted frame's rectangle back and the root viewport. The frame must
be centred in the window and drawn at the uniform letterbox scale min(width / 1280, height / 720), at 16:9, 21:9
and the 1280x720 reference size. EAWR_BOX_FIT_PICTURES names a folder the pictures are copied to.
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

REFERENCE = (1280.0, 720.0)

# #9946: a dialog's text is as sharp as the main menu's own text in the same window. The measure is the probe's
# edge_width: the mean width in pixels of the luminance edges in the middle of a button. The menus' root rasterises its
# text at the scale it is drawn at; the dialog frame must too. At a scale above 1 the width grows with the scale for
# every correct rendering (the strokes grow), so the dialog is compared with the main menu's button of the same window,
# not with a fixed number. Measured on the GPU rigs: the stretched dialog (before the fix) was 1.21 times the menu's
# width at 1600x900 and 1.52 times at 2560x1080; oversampled it is 0.93 and 1.08; at the 1280x720 reference both are
# 2.0 to 2.1 (1.05 times).
MAX_DIALOG_TO_MENU_EDGE_WIDTH = 1.12


def text(path):
    return (ROOT / path).read_text(encoding="utf-8")


class BoxFitContracts(unittest.TestCase):
    def test_every_front_end_box_is_built_with_the_fit_hook(self):
        source = text("apps/viewer/src/front_end_mode.cpp")
        hook = source.split("void fit_front_end_frame(Control& frame) {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("fit_letterbox_canvas_during_resize(frame,", hook)
        self.assertIn("Vector2(canvas_width, canvas_height)", hook)
        context = source.split("MessageBoxContext FrontEndMode::State::box_context() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("boxes.fit_frame = fit_front_end_frame;", context)
        # The raw construction of a context is gone: the notice box, the quit box and the load screen all take this one.
        self.assertNotIn("MessageBoxContext boxes{", source.replace("    MessageBoxContext boxes{", "", 1))
        for function in ("void FrontEndMode::State::show_notice(", "void FrontEndMode::State::ask_quit() {",
                         "void FrontEndMode::State::ask_tutorial_question() {"):
            body = source.split(function, 1)[1].split("\n}\n", 1)[0]
            self.assertIn("box_context()", body, function)
        load = source.split("case model::FrontEndScreen::load_game: {", 1)[1].split("break;", 1)[0]
        self.assertIn("context.boxes = box_context();", load)

    def test_the_box_and_the_load_screen_refit_every_frame_they_are_open(self):
        box = text("src/presentation/godot/ui/message_box_view.cpp")
        opened = box.split("bool EawrMessageBox::open(", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("fit_frame_ = context.fit_frame;", opened)
        self.assertLess(opened.index("parent.add_child(this);"), opened.index("fit_frame_(*built_.frame);"))
        process = box.split("void EawrMessageBox::_process(", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("fit_frame_(*built_.frame);", process)
        load = text("src/presentation/godot/ui/load_game_view.cpp")
        self.assertIn("boxes.fit_frame(*built_.frame);", load.split("bool EawrLoadGameScreen::open(", 1)[1])
        frame = load.split("void EawrLoadGameScreen::_process(", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("context_.boxes.fit_frame(*built_.frame);", frame)
        # An empty hook is the in-game screens' old placement: nothing else sets it.
        self.assertEqual(
            sorted(path for path in ("apps/viewer/src/front_end_mode.cpp", "apps/viewer/src/map_mode_hud.cpp",
                                     "apps/viewer/src/skirmish_setup_mode.cpp", "apps/viewer/src/galactic/galactic_mode.cpp")
                   if "fit_frame" in text(path)), ["apps/viewer/src/front_end_mode.cpp"])

    def test_the_scaled_frame_rasterises_its_text_at_the_drawn_scale(self):
        # #9946: a frame scaled by its transform draws its text from the canvas-size glyphs stretched (blurry) unless
        # its text is oversampled for the scale, as the menus' root does. Set before the first fit.
        source = text("apps/viewer/src/front_end_mode.cpp")
        hook = source.split("void fit_front_end_frame(Control& frame) {", 1)[1].split(chr(10) + "}" + chr(10), 1)[0]
        self.assertIn("frame.set_oversampling_with_scale(CanvasItem::OVERSAMPLING_WITH_SCALE_ENABLED);", hook)
        self.assertLess(hook.index("OVERSAMPLING_WITH_SCALE_ENABLED"), hook.index("fit_letterbox_canvas_during_resize(frame,"))

    def test_the_box_shares_the_answer_storage_with_the_front_end(self):
        header = text("src/presentation/godot/ui/message_box_view.hpp")
        self.assertIn("void set_result_sink(std::shared_ptr<int64_t> sink) noexcept", header)
        self.assertIn("std::shared_ptr<int64_t> result_sink_;", header)
        self.assertNotIn("int64_t* result_sink_", header)
        self.assertNotIn("int64_t* sink", header)
        source = text("apps/viewer/src/front_end_mode.cpp")
        self.assertIn("quit_box->set_result_sink(quit_answer);", source)
        self.assertNotIn("quit_answer.get()", source)

    def test_the_old_per_frame_quit_fit_is_gone(self):
        source = text("apps/viewer/src/front_end_mode.cpp")
        self.assertNotIn("fit_quit_box", source)


PROBE = '''extends Node
# Stages: the main menu, Load Game (default, hover Cancel), Cancel, the Tutorial picker, Play (refused: a notice box),
# the notice (default, hover OK, pressed OK).
var out := OS.get_environment("EAWR_BF_PROBE")
var stage := 0
var stage_start := 0
var started := 0
var seen_startup := false
var result := {"stages": [], "pictures": [], "frames": [], "sharpness": [], "labels": [], "menu": []}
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
func find_class_node(node: Node, wanted: String) -> Node:
    if node.get_class() == wanted:
        return node
    for child in node.get_children():
        var found := find_class_node(child, wanted)
        if found != null:
            return found
    return null
func live(node: Node) -> bool:
    return node != null and not node.is_queued_for_deletion()
func box() -> Node:
    var found := find_class_node(get_tree().root, "EawrMessageBox")
    return found if live(found) else null
func load_screen() -> Node:
    var found := find_class_node(get_tree().root, "EawrLoadGameScreen")
    return found if live(found) else null
func visible_named(node: Node, id: String) -> Control:
    # Several screens keep a gadget of the same name (the setup and staging screens): take the one on screen.
    if node is Control and node.name == id and node.is_visible_in_tree():
        return node
    for child in node.get_children():
        var found := visible_named(child, id)
        if found != null:
            return found
    return null
func gadget(root: Node, id: String) -> Control:
    if root == null:
        return null
    return visible_named(root, id)
func centre(control: Control) -> Vector2:
    return control.get_global_transform() * (control.size * 0.5)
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
func click(control: Control) -> void:
    var at := centre(control)
    motion(at)
    mouse(at, true)
    mouse(at, false)
func picture(label: String) -> void:
    var image := get_viewport().get_texture().get_image()
    var path := out + "-" + label + ".png"
    image.save_png(path)
    result["pictures"].append({"label": label, "path": path, "size": [image.get_width(), image.get_height()]})
func frame_of(owner: Node) -> Control:
    # The dialog frame is the modal layer's one child.
    for child in owner.get_children():
        for sub in child.get_children():
            if sub is Control and sub.get_class() == "EawrUiFrame":
                return sub
    return null
func note_frame(label: String, owner: Node) -> void:
    var frame := frame_of(owner)
    if frame == null:
        result["frames"].append({"label": label, "found": false})
        return
    var transform := frame.get_global_transform()
    var origin := transform.origin
    var scale := transform.get_scale()
    var size := frame.size
    result["frames"].append({"label": label, "found": true, "origin": [origin.x, origin.y], "scale": [scale.x, scale.y],
        "size": [size.x, size.y], "centre": [origin.x + size.x * scale.x * 0.5, origin.y + size.y * scale.y * 0.5]})
func note(name: String, value) -> void:
    result["stages"].append({"stage": name, "value": value, "ms": now() - started})
func edge_width(control: Control, inner: bool = true) -> float:
    # #9946 sharpness: the mean width in pixels of the horizontal luminance edges in the middle of a button, where its
    # text is. A step of height h blurred over w pixels has sum|d| = h and sum d^2 = h^2 / w, so
    # contrast * sum|d| / sum d^2 is w: about 1 for crisp glyph stems, 2 and more for text drawn small and stretched.
    var image := get_viewport().get_texture().get_image()
    var transform := control.get_global_transform()
    var origin := transform.origin
    var size := control.size * transform.get_scale()
    var from := 0.2 if inner else 0.0
    var upto := 0.8 if inner else 1.0
    var x0 := maxi(0, int(origin.x + size.x * from))
    var x1 := mini(image.get_width() - 1, int(origin.x + size.x * upto))
    var y0 := maxi(0, int(origin.y + size.y * (0.25 if inner else 0.0)))
    var y1 := mini(image.get_height() - 1, int(origin.y + size.y * (0.75 if inner else 1.0)))
    var sum_abs := 0.0
    var sum_square := 0.0
    var low := 1.0
    var high := 0.0
    for y in range(y0, y1 + 1):
        var previous := image.get_pixel(x0, y).get_luminance()
        for x in range(x0 + 1, x1 + 1):
            var value := image.get_pixel(x, y).get_luminance()
            var delta := absf(value - previous)
            sum_abs += delta
            sum_square += delta * delta
            low = minf(low, value)
            high = maxf(high, value)
            previous = value
    if sum_square <= 0.0:
        return -1.0
    return (high - low) * sum_abs / sum_square
func note_labels(label: String, owner: Node) -> void:
    # Every visible label of the dialog frame with its own text: the glyphs on a flat background, no button texture.
    var frame := frame_of(owner)
    var entries := []
    if frame != null:
        collect_labels(frame, entries)
    result["labels"].append({"label": label, "entries": entries})
func collect_labels(node: Node, entries: Array) -> void:
    if node is Control and node.get_class() == "EawrUiLabel" and node.is_visible_in_tree() and node.has_method("get_text"):
        var shown: String = node.get_text()
        if shown.strip_edges() != "":
            entries.append({"text": shown, "edge_width": edge_width(node, false), "size": [node.size.x, node.size.y]})
    for child in node.get_children():
        collect_labels(child, entries)
func note_sharpness(label: String, control: Control) -> void:
    result["sharpness"].append({"label": label, "edge_width": edge_width(control) if control != null else -1.0})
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
    var elapsed := now() - stage_start
    match stage:
        0:
            var present := startup_layer_present(get_tree().root)
            if present:
                seen_startup = true
            if not present and ((seen_startup and elapsed > 1000) or now() - started > 20000):
                go(1)
        1:
            if elapsed > 4500:
                motion(Vector2(4, 4))
                go(2)
        2:
            if elapsed > 500:
                var button := gadget(get_tree().root, "IDC_LOAD_GAME_MAIN")
                note("load_gadget", button != null)
                if button != null:
                    result["menu"].append({"label": "menu-load-game", "edge_width": edge_width(button)})
                if button == null:
                    go(99)
                else:
                    click(button)
                    go(3)
        3:
            var screen := load_screen()
            if screen != null and elapsed > 1500:
                note("load_open", true)
                note_frame("load", screen)
                picture("1-load-default")
                note_labels("load", screen)
                var cancel := gadget(screen, "IDC_LOAD_CANCEL_BUTTON")
                note_sharpness("load-cancel", cancel)
                var load := gadget(screen, "IDC_LOAD_GAME_BUTTON")
                note("load_button_disabled", load != null and load.disabled)
                if cancel == null:
                    go(99)
                else:
                    motion(centre(cancel))
                    go(4)
            elif elapsed > 8000:
                note("load_open", false)
                go(99)
        4:
            if elapsed > 900:
                picture("2-load-hover-cancel")
                var screen := load_screen()
                click(gadget(screen, "IDC_LOAD_CANCEL_BUTTON"))
                go(5)
        5:
            if elapsed > 1500:
                note("load_closed", load_screen() == null)
                motion(Vector2(4, 4))
                var tutorial := gadget(get_tree().root, "IDC_MAIN_MENU_TUTORIAL")
                note("tutorial_gadget", tutorial != null and not tutorial.disabled)
                if tutorial == null or tutorial.disabled:
                    go(99)
                else:
                    click(tutorial)
                    go(6)
        6:
            if elapsed > 1500:
                var picker_list := gadget(get_tree().root, "IDC_STAGING_MAP_LIST") as ItemList
                note("picker_rows", picker_list.item_count if picker_list != null else -1)
                if picker_list == null or picker_list.item_count == 0:
                    go(99)
                else:
                    var rect := picker_list.get_item_rect(0, true)
                    var at: Vector2 = picker_list.get_global_transform() * (rect.position + rect.size * 0.5)
                    motion(at)
                    mouse(at, true)
                    mouse(at, false)
                    go(7)
        7:
            if elapsed > 900:
                var play := gadget(get_tree().root, "IDC_PLAY_BUTTON")
                if play == null or play.disabled:
                    note("play_enabled", false)
                    go(99)
                else:
                    click(play)
                    go(8)
        8:
            var notice := box()
            if notice != null and elapsed > 1200:
                note("notice_open", true)
                note_frame("notice", notice)
                picture("3-notice-default")
                note_labels("notice", notice)
                var ok := gadget(notice, "IDC_DIALOG_BOX_BUTTON_LEFT")
                note_sharpness("notice-ok", ok)
                if ok == null:
                    go(99)
                else:
                    motion(centre(ok))
                    go(9)
            elif elapsed > 15000:
                note("notice_open", false)
                go(99)
        9:
            if elapsed > 900:
                picture("4-notice-hover-ok")
                var ok := gadget(box(), "IDC_DIALOG_BOX_BUTTON_LEFT")
                mouse(centre(ok), true)
                go(10)
        10:
            if elapsed > 700:
                picture("5-notice-pressed-ok")
                var ok := gadget(box(), "IDC_DIALOG_BOX_BUTTON_LEFT")
                mouse(centre(ok), false)
                go(11)
        11:
            if elapsed > 1500:
                note("notice_closed", box() == null)
                result["done"] = true
                save()
                go(100)
        99:
            result["done"] = false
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
class FrontEndBoxFitGpu(unittest.TestCase):
    def run_window(self, name, width, height):
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from window_close import close_windows_of
        output = Path(tempfile.mkdtemp(prefix="box-fit-"))
        project = output / "project"
        shutil.copytree(ROOT / "apps/viewer/project", project)
        (project / "box_fit_probe.gd").write_text(PROBE, encoding="utf-8")
        with (project / "project.godot").open("a", encoding="utf-8") as config:
            config.write('\n[autoload]\nBoxFitProbe="*res://box_fit_probe.gd"\n')
        prefix = output / name
        command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(project), "--windowed",
                   "--resolution", f"{width}x{height}", "--log-file", str(prefix) + ".engine.log", "--",
                   "--eawr-front-end", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
                   "--eawr-attract", "off", "--eawr-audio", "off",
                   "--eawr-save-dir", str(output / "saves"), "--eawr-report", str(prefix) + ".report.json"]
        env = dict(os.environ, EAWR_BF_PROBE=str(prefix))
        log_path = Path(str(prefix) + ".log")
        with open(log_path, "w", encoding="utf-8") as log:
            proc = subprocess.Popen(command, cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
            try:
                result_path = Path(str(prefix) + ".json")
                self.assertTrue(_wait_for(result_path, proc, 240), name + ": probe result missing")
                info = json.loads(result_path.read_text(encoding="utf-8"))
            finally:
                close_windows_of(proc.pid)
                try:
                    proc.wait(timeout=30)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
        keep = os.environ.get("EAWR_BOX_FIT_PICTURES")
        if keep:
            target = Path(keep) / name
            target.mkdir(parents=True, exist_ok=True)
            for item in info["pictures"]:
                shutil.copy2(item["path"], target / Path(item["path"]).name)
            (target / "probe.json").write_text(json.dumps(info, indent=1), encoding="utf-8")
        print(f"EAWR box fit {name} requested {width}x{height}: {json.dumps(info)}")
        return info

    def check(self, name, width, height):
        info = self.run_window(name, width, height)
        stages = {item["stage"]: item["value"] for item in info["stages"]}
        self.assertTrue(info.get("done"), (name, info))
        # A real window of the requested shape, no pinned viewport.
        self.assertEqual(info["window"], info["viewport"], info)
        window_w, window_h = info["window"]
        self.assertEqual(window_w * height, window_h * width, info)
        self.assertTrue(stages["load_open"] and stages["load_closed"] and stages["notice_open"] and stages["notice_closed"], info)
        # The disabled state: Load is off until a saved game is chosen.
        self.assertTrue(stages["load_button_disabled"], info)
        scale = min(window_w / REFERENCE[0], window_h / REFERENCE[1])
        frames = {item["label"]: item for item in info["frames"]}
        for label in ("load", "notice"):
            frame = frames[label]
            self.assertTrue(frame["found"], (label, info))
            # Uniform scale, undistorted.
            self.assertAlmostEqual(frame["scale"][0], scale, delta=0.01, msg=(label, info))
            self.assertAlmostEqual(frame["scale"][1], scale, delta=0.01, msg=(label, info))
            # Centred in the window (whole-pixel offset: half a pixel either way).
            self.assertAlmostEqual(frame["centre"][0], window_w / 2, delta=1.5, msg=(label, info))
            self.assertAlmostEqual(frame["centre"][1], window_h / 2, delta=1.5, msg=(label, info))
            # The frame stays inside the window.
            width_px = frame["size"][0] * frame["scale"][0]
            height_px = frame["size"][1] * frame["scale"][1]
            self.assertGreaterEqual(frame["origin"][0], -1, (label, info))
            self.assertGreaterEqual(frame["origin"][1], -1, (label, info))
            self.assertLessEqual(frame["origin"][0] + width_px, window_w + 1, (label, info))
            self.assertLessEqual(frame["origin"][1] + height_px, window_h + 1, (label, info))
        # #9946: the dialog's text is as crisp as the menu's, not drawn at canvas size and stretched.
        sharpness = {item["label"]: item["edge_width"] for item in info["sharpness"]}
        self.assertEqual(sorted(sharpness), ["load-cancel", "notice-ok"], info)
        self.assertEqual([item["label"] for item in info["menu"]], ["menu-load-game"], info)
        menu = info["menu"][0]["edge_width"]
        self.assertGreater(menu, 0, info)
        dialogs = sum(sharpness.values()) / len(sharpness)
        self.assertGreater(min(sharpness.values()), 0, info)
        self.assertLessEqual(dialogs / menu, MAX_DIALOG_TO_MENU_EDGE_WIDTH, (name, dialogs, menu, info))
        sizes = [tuple(item["size"]) for item in info["pictures"]]
        self.assertEqual(len(sizes), 5, info)
        self.assertTrue(all(size == tuple(info["window"]) for size in sizes), info)
        for item in info["pictures"]:
            self.assertGreater(Path(item["path"]).stat().st_size, 10000, item)
        return frames

    def test_reference_size_is_unchanged(self):
        frames = self.check("ref-1280x720", 1280, 720)
        for frame in frames.values():
            self.assertAlmostEqual(frame["scale"][0], 1.0, delta=0.001)

    def test_16_9(self):
        self.check("stock-1600x900", 1600, 900)

    def test_21_9_short(self):
        self.check("stock-1680x720", 1680, 720)

    def test_21_9_wide(self):
        self.check("stock-2560x1080", 2560, 1080)


if __name__ == "__main__":
    unittest.main()
