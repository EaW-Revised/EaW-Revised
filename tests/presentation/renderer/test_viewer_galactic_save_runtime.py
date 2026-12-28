"""GHUD-S18/19: native player save/load, first restored HUD and refusal preservation."""
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import unittest
import struct

try:
    from . import save_view_test_support as view
    from . import test_viewer_planet_hud_runtime as support
    from .campaign_space_cases import qualified_campaign_arguments
except ImportError:
    import save_view_test_support as view
    import test_viewer_planet_hud_runtime as support
    from campaign_space_cases import qualified_campaign_arguments


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticSaveRuntime(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # D1/UI-F3: every launch uses fonts extracted from this host's install,
        # independent of an existing checkout cache or the caller's environment.
        cls.font_cache = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-save-fonts-"))
        extracted = subprocess.run([
            sys.executable, str(support.ROOT / "tools/fonts/extract_eaw_fonts.py"),
            "--game-root", support.GAME_ROOT, "--out", str(cls.font_cache),
            "--allow-unknown-build", "--json"], capture_output=True, text=True, timeout=120)
        if extracted.returncode != 0:
            raise RuntimeError(extracted.stdout + extracted.stderr)

    def roundtrip(self, child=False):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-save-"))
        report = directory / "report.json"
        driver = directory / "driver.gd"
        trace = directory / "trace.json"
        driver.write_text('''extends SceneTree
var elapsed = 0.0
var beat = 0.0
var phase = 0
var clip_frames = 0
var clip_tick = 0
var instance
var restored = false
var last_click = "none"
var wait_for_child = CHILD
var font_checks = {}
func _initialize():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
    DirAccess.make_dir_recursive_absolute("user://saves")
    var disposable = FileAccess.open("user://saves/Disposable.eawrsave", FileAccess.WRITE)
    disposable.store_string("invalid disposable checkpoint")
    disposable.close()
func key(code):
    for pressed in [true, false]:
        var event = InputEventKey.new()
        event.keycode = code
        event.pressed = pressed
        Input.parse_input_event(event)
func check_world():
    var menu = instance.find_child("GalacticSaveMenu", true, false)
    if menu != null and menu.get_meta("save_world_leaks", 0) != 0:
        finish("world selection leaked after " + str(last_click)); return false
    return true
func click(node, point = Vector2.ZERO, double = false):
    last_click = node.name
    if point == Vector2.ZERO:
        point = node.get_global_rect().get_center()
    for pressed in [true, false]:
        var event = InputEventMouseButton.new()
        event.position = point
        event.global_position = point
        event.button_index = MOUSE_BUTTON_LEFT
        event.double_click = double
        event.pressed = pressed
        Input.parse_input_event(event)
    call_deferred("check_world")
func button(parent, id):
    var node = parent.find_child(id, true, false)
    if node == null or not node.is_visible_in_tree() or node.disabled:
        return false
    click(node)
    return true
func row(parent, name, double = false):
    var list = parent.find_child("IDC_SAVE_GAME_LIST", true, false)
    for i in list.item_count:
        if list.get_item_text(i) == name:
            click(list, list.global_position + list.get_item_rect(i).get_center(), double)
            return true
    return false
func acknowledged(menu):
    var modal = menu.find_child("SaveModal", true, false)
    if modal == null or not modal.is_visible_in_tree(): return false
    var has_button = false
    for control in modal.find_children("IDC_DIALOG_BOX_BUTTON_LEFT", "", true, false):
        if control.is_visible_in_tree() and not control.disabled:
            has_button = true
    if not has_button: return false
    # Replacing a queued-for-deletion checking dialog in the same frame can
    # give its replacement an automatic Godot name. Inspect the visible
    # caption rather than relying on the frame's resource name.
    for caption in modal.find_children("IDC_CAPTION", "", true, false):
        if caption.is_visible_in_tree():
            var text = str(caption.get_meta("save_caption", ""))
            return not (text.begins_with("Checking saved mods") or text.begins_with("Saving") or text.begins_with("Loading"))
    return false
func finish(error):
    if error != "": root.get_texture().get_image().save_png(OUTPUT + "/driver-failure.png")
    var out = FileAccess.open(TRACE, FileAccess.WRITE)
    out.store_string(JSON.stringify({"error": error, "restored": restored, "phase": phase, "fonts": font_checks}))
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit(0 if error == "" else 2)
func capture_dialog(panel, title_name, button_name, name):
    if panel == null or not panel.is_visible_in_tree(): return false
    var title = panel.find_child(title_name, true, false)
    var button = panel.find_child(button_name, true, false)
    var title_face = title.get_theme_font("L_Text").get_font_name()
    var button_face = button.get_theme_font("Push_Button").get_font_name()
    var title_size = title.get_theme_font_size("L_Text")
    var button_size = button.get_theme_font_size("Push_Button")
    # Stock GUIDialogs overrides and UI-F1: 14pt -> 22px, 8pt -> 12px at 720p.
    if title_face != "Empire At War Bold" or button_face != "Empire At War Bold" or title_size != 22 or button_size != 12:
        finish("authored dialog font differs: " + name + " title=" + title_face + "/" + str(title_size) + " button=" + button_face + "/" + str(button_size))
        return false
    font_checks[name] = {"title_face": title_face, "title_pixels": title_size, "button_face": button_face, "button_pixels": button_size}
    root.get_texture().get_image().save_png(OUTPUT + "/" + name + ".png")
    return true
func _process(delta):
    if not check_world(): return false
    if phase >= 3 and phase <= 6 and clip_frames < 30:
        clip_tick += 1
        if clip_tick % 3 == 0:
            root.get_texture().get_image().save_png(OUTPUT + ("/menu-frame-%03d.png" % clip_frames))
            clip_frames += 1
    elapsed += delta
    beat += delta
    if elapsed > 600:
        finish("save/load driver timed out at phase " + str(phase))
        return false
    if elapsed < 1.0 or beat < 0.15:
        return false
    beat = 0
    var menu = instance.find_child("GalacticSaveMenu", true, false)
    var esc = null if menu == null else menu.find_child("IDD_GAME_OPTIONS_DIALOG", true, false)
    var save = null if menu == null else menu.find_child("IDD_SAVE_GAME_DIALOG", true, false)
    var load_panel = null if menu == null else menu.find_child("IDD_LOAD_GAME_DIALOG", true, false)
    var modal = null if menu == null else menu.find_child("SaveModal", true, false)
    match phase:
        0:
            if wait_for_child and instance.find_child("CampaignSpaceBattleReady", true, false) == null:
                return false
            key(KEY_ESCAPE); phase = 1
        1:
            # Escape is refused while the battle's loading state is still shown: press it again.
            if esc == null or not esc.is_visible_in_tree():
                key(KEY_ESCAPE); return false
            if not capture_dialog(esc, "IDC_STATIC_MEDIUM", "IDC_GAME_OPTIONS_RESUME", "escape"): return false
            if button(esc, "IDC_GAME_OPTIONS_RESUME"): phase = 2
        2:
            if not menu.visible: key(KEY_ESCAPE); phase = 3
        3:
            if button(esc, "IDC_SAVE_GAME"): phase = 4
        4:
            if not capture_dialog(save, "IDC_STATIC_BIG", "IDC_SAVE_GAME_BUTTON", "save"): return false
            if button(save, "IDC_SAVE_CANCEL_BUTTON"): phase = 5
        5:
            if button(esc, "IDC_LOAD_GAME"): phase = 6
        6:
            if not capture_dialog(load_panel, "IDC_STATIC_MEDIUM", "IDC_LOAD_GAME_BUTTON", "load"): return false
            if button(load_panel, "IDC_LOAD_CANCEL_BUTTON"): phase = 7
        7:
            if button(esc, "IDC_SAVE_GAME"): phase = 8
        8:
            var name = save.find_child("SaveName", true, false)
            if name.max_length != 63: finish("filename limit differs"); return false
            name.text = "[QuickSave]"
            if button(save, "IDC_SAVE_GAME_BUTTON"): phase = 9
        9:
            var name = save.find_child("SaveName", true, false)
            if name.text != "": finish("reserved name was not cleared"); return false
            name.text = "GPU Roundtrip"
            if button(save, "IDC_SAVE_GAME_BUTTON"): phase = 10
        10:
            if acknowledged(menu):
                var caption = modal.find_child("IDC_CAPTION", true, false).get_meta("save_caption")
                if caption != "Game Saved": finish("manual publication failed: " + str(caption)); return false
                root.get_texture().get_image().save_png(SAVED)
                if button(modal, "IDC_DIALOG_BOX_BUTTON_LEFT"): phase = 11
        11:
            if button(esc, "IDC_SAVE_GAME"): phase = 12
        12:
            if row(save, "GPU Roundtrip"): phase = 13
        13:
            if button(save, "IDC_SAVE_GAME_BUTTON"): phase = 14
        14:
            if button(modal, "IDC_DIALOG_BOX_BUTTON_RIGHT"): phase = 15
        15:
            if button(save, "IDC_SAVE_GAME_BUTTON"): phase = 16
        16:
            if button(modal, "IDC_DIALOG_BOX_BUTTON_LEFT"): phase = 17
        17:
            if acknowledged(menu) and button(modal, "IDC_DIALOG_BOX_BUTTON_LEFT"): phase = 171
        171:
            if button(esc, "IDC_SAVE_GAME"): phase = 172
        172:
            if row(save, "GPU Roundtrip"): phase = 173
        173:
            # A changed name colliding with another file is a new-name request,
            # not selected-row overwrite confirmation. The provider refuses it.
            save.find_child("SaveName", true, false).text = "Disposable"
            if button(save, "IDC_SAVE_GAME_BUTTON"): phase = 174
        174:
            if acknowledged(menu):
                if modal.find_child("IDC_CAPTION", true, false).get_meta("save_caption") == "Game Saved":
                    finish("failed publication falsely acknowledged"); return false
                if button(modal, "IDC_DIALOG_BOX_BUTTON_LEFT"): phase = 18
        18:
            if button(esc, "IDC_SAVE_GAME"): phase = 19
        19:
            if row(save, "Disposable"): phase = 20
        20:
            if button(save, "IDC_DELETE_GAME_BUTTON"): phase = 21
        21:
            if button(modal, "IDC_DIALOG_BOX_BUTTON_RIGHT"): phase = 22
        22:
            if button(save, "IDC_DELETE_GAME_BUTTON"): phase = 23
        23:
            if button(modal, "IDC_DIALOG_BOX_BUTTON_LEFT"): phase = 24
        24:
            if FileAccess.file_exists("user://saves/Disposable.eawrsave"): return false
            if button(save, "IDC_SAVE_CANCEL_BUTTON"): phase = 25
        25:
            if button(esc, "IDC_LOAD_GAME"): phase = 26
        26:
            if row(load_panel, "GPU Roundtrip"): phase = 27
        27:
            if wait_for_child:
                if row(load_panel, "GPU Roundtrip", true): phase = 28
            elif button(load_panel, "IDC_LOAD_GAME_BUTTON"): phase = 28
        28:
            if not menu.visible:
                restored = true
                root.get_texture().get_image().save_png(RESTORED)
                if wait_for_child: phase = 37
                else: key(KEY_F6); phase = 30
        30:
            if acknowledged(menu):
                # F5 during a persistent save acknowledgement retains an intent;
                # it runs after Okay, without dismissing or dropping the modal.
                key(KEY_F5); phase = 300
        300:
            if acknowledged(menu) and button(modal, "IDC_DIALOG_BOX_BUTTON_LEFT"): phase = 301
        301:
            if not menu.visible: phase = 31
        31:
            if not menu.visible: key(KEY_F6); phase = 32
        32:
            if acknowledged(menu) and button(modal, "IDC_DIALOG_BOX_BUTTON_LEFT"): phase = 33
        33:
            if not menu.visible: key(KEY_F5); phase = 34
        34:
            if not menu.visible: phase = 37
        37:
            var corrupt = FileAccess.open("user://saves/Corrupt.eawrsave", FileAccess.WRITE)
            corrupt.store_string("invalid checkpoint"); corrupt.close()
            key(KEY_ESCAPE); phase = 38
        38:
            # The restored battle shows its loading state again: Escape is refused until it is up.
            if esc == null or not esc.is_visible_in_tree():
                key(KEY_ESCAPE); return false
            if button(esc, "IDC_LOAD_GAME"): phase = 39
        39:
            if row(load_panel, "Corrupt"): phase = 40
        40:
            if button(load_panel, "IDC_LOAD_GAME_BUTTON"): phase = 41
        41:
            if acknowledged(menu):
                var caption = str(modal.find_child("IDC_CAPTION", true, false).get_meta("save_caption", ""))
                if not caption.contains("EAWR-CKP-0101"):
                    finish("corrupt save did not report a truncated checkpoint: " + caption); return false
                root.get_texture().get_image().save_png(REFUSED)
                finish("")
    return false
'''.replace("CHILD", "true" if child else "false")
            .replace("TRACE", json.dumps(str(trace).replace("\\", "/")))
            .replace("SAVED", json.dumps(str(directory / "saved.png").replace("\\", "/")))
            .replace("RESTORED", json.dumps(str(directory / "restored.png").replace("\\", "/")))
            .replace("REFUSED", json.dumps(str(directory / "refused.png").replace("\\", "/")))
            .replace("OUTPUT", json.dumps(directory.as_posix()))
            , encoding="utf-8")
        arguments = [
            os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-game-root", support.GAME_ROOT,
            "--eawr-font-cache", str(self.font_cache),
            "--eawr-lighting", "sh", "--eawr-shadows", "on", "--eawr-report", str(report)]
        if child:
            arguments += qualified_campaign_arguments("save")
        else:
            arguments += ["--eawr-galactic", "Sandbox_Equal_Footing_Empire", "--eawr-galactic-paused", "yes"]
        result = subprocess.run(arguments, cwd=support.ROOT, capture_output=True, text=True, timeout=900)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(result.returncode, 0, data.get("failure") or result.stdout + result.stderr)
        trace_data = json.loads(trace.read_text(encoding="utf-8"))
        self.assertEqual(trace_data["error"], "")
        self.assertEqual(set(trace_data["fonts"]), {"escape", "save", "load"})
        self.assertEqual(data["save_controls"]["saved"], 2 if child else 4)
        self.assertEqual(data["save_controls"]["loaded"], 1 if child else 3, "corrupt refusal replaced the successful owner")
        self.assertTrue(data["save_controls"]["visible"], "load refusal discarded the old menu/view")
        self.assertNotEqual(data["save_controls"]["message"], "Game loaded.")
        self.assertGreater(data["save_controls"]["restored_tick"], 0)
        self.assertEqual(data["failure"], "")
        self.assertEqual(data["save_controls"]["world_leaks"], 0, "modal clicks leaked into world selection")
        self.assertEqual(data["save_controls"]["widget_failure"], "")
        self.assertGreaterEqual(data["save_controls"]["requests_after_fade"], 3)
        if child:
            self.assertTrue(data["space_cycle_proof"]["moved"] and data["space_cycle_proof"]["fight_enabled"])
            self.assertTrue(data["space_cycle_proof"]["save_ready"])
            self.assertTrue(data["space_cycle_proof"]["map"].lower().endswith(".ted"))
            self.assertGreater(data["save_controls"]["restored_conflict"], 0)
            self.assertEqual(data["handoff"]["conflict"], data["save_controls"]["restored_conflict"])
            self.assertEqual(data["handoff"]["child_ready_tick"], data["save_controls"]["restored_child_tick"],
                             "loaded success preceded the retained MapMode readiness barrier")
            # SK-ARR-01: the fresh battle opened with the arrival cinematic; the battle restored past its start plays none.
            gate = data["arrival_cinematic"]["gate"]
            self.assertTrue(gate and gate[0] == {"ready_tick": 0, "admitted": True}, gate)
            restored = [row for row in gate if row["ready_tick"] > 0]
            self.assertTrue(restored and not any(row["admitted"] for row in restored), gate)
        for name in ("escape.png", "save.png", "load.png", "saved.png", "restored.png", "refused.png"):
            self.assertTrue((directory / name).is_file())

    def run_viewer(self, directory, driver_source, extra):
        report = directory / ("report-%d.json" % len(list(directory.glob("report-*.json"))))
        driver = directory / "driver.gd"
        driver.write_text(driver_source, encoding="utf-8")
        arguments = [
            os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-game-root", support.GAME_ROOT,
            "--eawr-font-cache", str(self.font_cache),
            "--eawr-lighting", "sh", "--eawr-shadows", "on", "--eawr-report", str(report)] + extra
        result = subprocess.run(arguments, cwd=support.ROOT, capture_output=True, text=True, timeout=900)
        (directory / (report.stem + ".log")).write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        return result, json.loads(report.read_text(encoding="utf-8"))

    def test_restore_at_start_matches_in_campaign_load(self):
        """#3035: GalacticMode restore_save prepares the save's own campaign, then loads it
        through the same prepare/accept route as the in-campaign Load Game."""
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-restore-"))
        saves = directory / "saves"
        trace = json.dumps(str(directory / "trace.json").replace("\\", "/"))
        common = '''extends SceneTree
var elapsed = 0.0
var beat = 0.0
var phase = 0
var instance
func _initialize():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func key(code):
    for pressed in [true, false]:
        var event = InputEventKey.new()
        event.keycode = code
        event.pressed = pressed
        Input.parse_input_event(event)
func click(node, point = Vector2.ZERO):
    if point == Vector2.ZERO:
        point = node.get_global_rect().get_center()
    for pressed in [true, false]:
        var event = InputEventMouseButton.new()
        event.position = point
        event.global_position = point
        event.button_index = MOUSE_BUTTON_LEFT
        event.pressed = pressed
        Input.parse_input_event(event)
func button(parent, id):
    var node = null if parent == null else parent.find_child(id, true, false)
    if node == null or not node.is_visible_in_tree() or node.disabled:
        return false
    click(node)
    return true
func finish(error):
    var out = FileAccess.open(TRACE, FileAccess.WRITE)
    out.store_string(JSON.stringify({"error": error, "phase": phase}))
    out.close()
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit(0 if error == "" else 2)
'''.replace("TRACE", trace)
        save_and_load = common + '''func _process(delta):
    elapsed += delta
    beat += delta
    if elapsed > 600:
        finish("save/load driver timed out at phase " + str(phase)); return false
    if elapsed < 1.0 or beat < 0.15:
        return false
    beat = 0
    var menu = instance.find_child("GalacticSaveMenu", true, false)
    var esc = null if menu == null else menu.find_child("IDD_GAME_OPTIONS_DIALOG", true, false)
    var save = null if menu == null else menu.find_child("IDD_SAVE_GAME_DIALOG", true, false)
    var load_panel = null if menu == null else menu.find_child("IDD_LOAD_GAME_DIALOG", true, false)
    var modal = null if menu == null else menu.find_child("SaveModal", true, false)
    match phase:
        0:
            key(KEY_ESCAPE); phase = 1
        1:
            # The campaign's intro objectives window takes the first Escape: press it again until the menu is up.
            if esc == null or not esc.is_visible_in_tree():
                key(KEY_ESCAPE); return false
            if button(esc, "IDC_SAVE_GAME"): phase = 2
        2:
            save.find_child("SaveName", true, false).text = "Restore Start"
            if button(save, "IDC_SAVE_GAME_BUTTON"): phase = 3
        3:
            var panel = menu.find_child("IDD_DIALOG_BOX1", true, false)
            if panel != null and panel.is_visible_in_tree() and button(modal, "IDC_DIALOG_BOX_BUTTON_LEFT"): phase = 4
        4:
            if button(esc, "IDC_LOAD_GAME"): phase = 5
        5:
            var list = load_panel.find_child("IDC_SAVE_GAME_LIST", true, false)
            for i in list.item_count:
                if list.get_item_text(i) == "Restore Start":
                    click(list, list.global_position + list.get_item_rect(i).get_center()); phase = 6
        6:
            if button(load_panel, "IDC_LOAD_GAME_BUTTON"): phase = 7
        7:
            if not menu.visible:
                root.get_texture().get_image().save_png(IMAGE)
                finish("")
    return false
'''.replace("IMAGE", json.dumps(str(directory / "in-campaign.png").replace("\\", "/")))
        settle = common + '''func _process(delta):
    elapsed += delta
    if elapsed > 3.0:
        root.get_texture().get_image().save_png(IMAGE)
        finish("")
    return false
'''.replace("IMAGE", json.dumps(str(directory / "at-start.png").replace("\\", "/")))
        save_dir = ["--eawr-galactic-save-dir", str(saves)]
        result, first = self.run_viewer(directory, save_and_load, [
            "--eawr-galactic", "Sandbox_Equal_Footing_Empire", "--eawr-galactic-paused", "yes"] + save_dir)
        self.assertEqual(result.returncode, 0, first.get("failure") or result.stdout + result.stderr)
        self.assertEqual(json.loads((directory / "trace.json").read_text(encoding="utf-8"))["error"], "")
        self.assertTrue((saves / "Restore Start.eawrsave").is_file())
        self.assertEqual(first["save_controls"]["loaded"], 1)
        in_campaign = first["save_controls"]["restored_hash"]
        self.assertEqual(len(in_campaign), 64)

        result, second = self.run_viewer(directory, settle, ["--eawr-galactic-restore", "Restore Start"] + save_dir)
        self.assertEqual(result.returncode, 0, second.get("failure") or result.stdout + result.stderr)
        self.assertEqual(second["failure"], "")
        self.assertTrue(second["save_controls"]["started_from_save"])
        self.assertEqual(second["save_controls"]["loaded"], 1)
        self.assertEqual(second["save_controls"]["restored_hash"], in_campaign,
                         "restore-at-start differs from the in-campaign load of the same save")
        self.assertEqual(second["save_controls"]["restored_tick"], first["save_controls"]["restored_tick"])
        for name in ("in-campaign.png", "at-start.png"):
            self.assertTrue((directory / name).is_file())

        result, refused = self.run_viewer(directory, settle, ["--eawr-galactic-restore", "Missing Save"] + save_dir)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Save not found", refused["failure"])
        self.assertEqual(refused["status"], "failed")

    def test_quick_load_without_a_quick_save_does_nothing(self):
        """WGS-59: no quick-save file, no menu, no mod check and no error."""
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-noquick-"))
        trace = directory / "trace.json"
        driver = '''extends SceneTree
var elapsed = 0.0
var phase = 0
var instance
func _initialize():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func key(code):
    for pressed in [true, false]:
        var event = InputEventKey.new()
        event.keycode = code
        event.pressed = pressed
        Input.parse_input_event(event)
func finish(error):
    var out = FileAccess.open(TRACE, FileAccess.WRITE)
    out.store_string(JSON.stringify({"error": error}))
    out.close()
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit(0 if error == "" else 2)
func _process(delta):
    elapsed += delta
    var menu = instance.find_child("GalacticSaveMenu", true, false)
    if phase == 0 and elapsed > 3.0:
        key(KEY_F5); phase = 1; elapsed = 0.0
    elif phase == 1 and elapsed > 3.0:
        if menu != null and menu.visible:
            finish("quick load without a quick save opened the menu")
        else:
            finish("")
    return false
'''.replace("TRACE", json.dumps(str(trace).replace("\\", "/")))
        result, report = self.run_viewer(directory, driver, [
            "--eawr-galactic", "Sandbox_Equal_Footing_Empire", "--eawr-galactic-paused", "yes",
            "--eawr-galactic-save-dir", str(directory / "saves")])
        self.assertEqual(result.returncode, 0, report.get("failure") or result.stdout + result.stderr)
        self.assertEqual(json.loads(trace.read_text(encoding="utf-8"))["error"], "")
        self.assertEqual(report["save_controls"]["modal_admissions"], 0)
        self.assertFalse(report["save_controls"]["visible"])
        self.assertEqual(report["failure"], "")

    def test_player_save_load_and_corrupt_refusal(self):
        self.roundtrip()

    def test_retained_child_save_load_and_corrupt_refusal(self):
        self.roundtrip(child=True)

    def test_campaign_battle_keeps_camera_and_control_groups(self):
        """BVS-01..BVS-04: a campaign battle saved, changed, saved, loaded and saved again."""
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-save-view-"))
        saves = directory / "saves"
        saves.mkdir()
        trace = directory / "trace.json"
        driver = '''extends SceneTree
var elapsed = 0.0
var beat = 0.0
var step = 0
var instance
# Each entry is one beat's work; an entry repeats until it returns true.
var plan = [battle_live, save.bind("Opening"), play, save.bind("Played"), load_played, battle_live, save.bind("Loaded")]
var stage = 0
func _initialize():
    OS.set_environment("EAWR_TEST_BATTLE_INPUT_PROBE", "1")
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func key(code, ctrl = false):
    for pressed in [true, false]:
        var event = InputEventKey.new()
        event.keycode = code
        event.physical_keycode = code
        event.ctrl_pressed = ctrl
        event.pressed = pressed
        Input.parse_input_event(event)
func click(at):
    for pressed in [true, false]:
        var event = InputEventMouseButton.new()
        event.position = at
        event.global_position = at
        event.button_index = MOUSE_BUTTON_LEFT
        event.pressed = pressed
        Input.parse_input_event(event)
func wheel_in():
    for pressed in [true, false]:
        var event = InputEventMouseButton.new()
        event.position = Vector2(640, 300)
        event.global_position = event.position
        event.button_index = MOUSE_BUTTON_WHEEL_UP
        event.factor = 1.0
        event.pressed = pressed
        Input.parse_input_event(event)
func menu():
    return instance.find_child("GalacticSaveMenu", true, false)
func dialog(id):
    var node = null if menu() == null else menu().find_child(id, true, false)
    return node if node != null and node.is_visible_in_tree() else null
func button(parent, id):
    var node = null if parent == null else parent.find_child(id, true, false)
    if node == null or not node.is_visible_in_tree() or node.disabled: return false
    click(node.get_global_rect().get_center())
    return true
func row(parent, name):
    var list = parent.find_child("IDC_SAVE_GAME_LIST", true, false)
    for i in list.item_count:
        if list.get_item_text(i) == name:
            click(list.global_position + list.get_item_rect(i).get_center())
            return true
    return false
func finish(error):
    if error != "": root.get_texture().get_image().save_png(OUTPUT + "/driver-failure.png")
    var out = FileAccess.open(TRACE, FileAccess.WRITE)
    out.store_string(JSON.stringify({"error": error}))
    out.close()
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit(0 if error == "" else 2)
func battle_live():
    if menu() != null and menu().visible: return false
    # A solo campaign battle waits behind its loading screen for Begin, also after a load.
    if button(instance, "IDC_BEGIN_BUTTON"): return false
    var battle = instance.find_child("CampaignSpaceBattleReady", true, false)
    return battle != null and battle.get_meta("eawr_test_battle_input_live", false)
func play():
    # Select everything, store it as group 1, zoom in, then press 1 twice: the camera looks at the group.
    match stage:
        0: key(KEY_A, true)
        1: key(KEY_1, true)
        2, 3, 4: wheel_in()
        10: key(KEY_1); key(KEY_1)
        14: stage = 0; return true
    stage += 1
    return false
func save(name):
    match stage:
        0:
            if dialog("IDD_GAME_OPTIONS_DIALOG") == null: key(KEY_ESCAPE)
            elif button(dialog("IDD_GAME_OPTIONS_DIALOG"), "IDC_SAVE_GAME"): stage = 1
        1:
            if dialog("IDD_SAVE_GAME_DIALOG") != null:
                dialog("IDD_SAVE_GAME_DIALOG").find_child("SaveName", true, false).text = name
                if button(dialog("IDD_SAVE_GAME_DIALOG"), "IDC_SAVE_GAME_BUTTON"): stage = 2
        2:
            var modal = dialog("SaveModal")
            if modal != null and FileAccess.file_exists(SAVES + "/" + name + ".eawrsave") and button(modal, "IDC_DIALOG_BOX_BUTTON_LEFT"): stage = 3
        3:
            if dialog("SaveModal") == null and button(dialog("IDD_GAME_OPTIONS_DIALOG"), "IDC_GAME_OPTIONS_RESUME"): stage = 4
        4:
            if not menu().visible: stage = 0; return true
    return false
func load_played():
    match stage:
        0:
            if dialog("IDD_GAME_OPTIONS_DIALOG") == null: key(KEY_ESCAPE)
            elif button(dialog("IDD_GAME_OPTIONS_DIALOG"), "IDC_LOAD_GAME"): stage = 1
        1:
            if dialog("IDD_LOAD_GAME_DIALOG") != null and row(dialog("IDD_LOAD_GAME_DIALOG"), "Played"): stage = 2
        2:
            if button(dialog("IDD_LOAD_GAME_DIALOG"), "IDC_LOAD_GAME_BUTTON"): stage = 3
        3:
            if not menu().visible: stage = 0; return true
    return false
func _process(delta):
    elapsed += delta
    beat += delta
    if step >= plan.size() or beat < 0.2: return false
    beat = 0.0
    if elapsed > 300:
        finish("timed out at step " + str(step) + " stage " + str(stage))
        step = plan.size()
        return false
    if plan[step].call():
        step += 1
        if step == plan.size(): finish("")
    return false
'''.replace("TRACE", json.dumps(trace.as_posix())).replace("SAVES", json.dumps(saves.as_posix())).replace("OUTPUT", json.dumps(directory.as_posix()))
        result, report = self.run_viewer(directory, driver, qualified_campaign_arguments("save") + [
            "--eawr-galactic-save-dir", str(saves)])
        self.assertEqual(json.loads(trace.read_text(encoding="utf-8"))["error"], "", result.stdout[-4000:])
        self.assertEqual(result.returncode, 0, report.get("failure") or result.stdout + result.stderr)
        self.assertEqual(report["save_controls"]["loaded"], 1)
        opening, played, loaded = (view.campaign_view((saves / (name + ".eawrsave")).read_bytes())
                                   for name in ("Opening", "Played", "Loaded"))
        self.assertTrue(opening[2] and played[2] and loaded[2], "every save holds the live space camera")
        self.assertEqual(opening[3], {}, "a fresh battle has no control groups")
        self.assertTrue(played[3].get(1), "the played battle stored control group 1")
        self.assertTrue(view.camera_differences(opening[2], played[2]), "the player moved the camera")
        self.assertEqual(loaded[:2], played[:2], "the same battle on the same seat")
        self.assertEqual(loaded[3], played[3], "the loaded battle has the saved control groups, in order")
        self.assertEqual(view.camera_differences(played[2], loaded[2]), {}, "the loaded battle opens with the saved camera")
        print("CAMPAIGN-SAVE-VIEW,conflict=%d,group=%d,opening_zoom=%.3f,zoom=%.3f" % (
            loaded[0], len(loaded[3][1]), opening[2]["zoom"], loaded[2]["zoom"]))

    def test_save_load_during_pending_prompt_and_summary(self):
        """WGS-P01: manual recovery at both real live conflict presentation barriers."""
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-prompt-save-"))
        driver = r'''extends SceneTree
var instance
var elapsed = 0.0
var beat = 0.0
var phase = 0
var summary = false
var resaved = false
var original = []
var restored = []
var quiet_since = 0.0
var roundtrips = []
var original_planets = {}
func _initialize():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func key(code):
    for pressed in [true, false]:
        var event = InputEventKey.new()
        event.keycode = code
        event.pressed = pressed
        Input.parse_input_event(event)
func control(parent, name):
    return null if parent == null else parent.find_child(name, true, false)
func ready(node):
    return node != null and node.is_visible_in_tree() and not node.is_disabled()
func click(parent, name):
    var node = control(parent, name)
    if not ready(node): return false
    for pressed in [true, false]:
        var event = InputEventMouseButton.new()
        event.position = node.get_global_rect().get_center()
        event.global_position = event.position
        event.button_index = MOUSE_BUTTON_LEFT
        event.pressed = pressed
        Input.parse_input_event(event)
    return true
func captions(node):
    var result = []
    if node == null: return result
    if node is Control and node.is_visible_in_tree() and node.has_meta("battle_caption"):
        result.append(str(node.get_meta("battle_caption")))
    for child in node.get_children(): result.append_array(captions(child))
    return result
func planet_labels(node):
    var result = {}
    if node is Label and str(node.name).begins_with("planet_name_"):
        result[str(node.name)] = {"text": node.text, "colour": str(node.get_theme_color("font_color")),
            "tooltip": node.tooltip_text}
    for child in node.get_children(): result.merge(planet_labels(child))
    return result
func finish(error):
    var file = FileAccess.open(TRACE, FileAccess.WRITE)
    file.store_string(JSON.stringify({"error": error, "phase": phase, "original": original, "restored": restored, "roundtrips": roundtrips}))
    file.close()
    instance.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit(0 if error == "" else 2)
func _process(delta):
    elapsed += delta
    beat += delta
    if elapsed > 300: finish("prompt save timed out"); return false
    if beat < 0.2: return false
    beat = 0
    var battle = control(instance, "CampaignBattleDialog")
    var menu = control(instance, "GalacticSaveMenu")
    var esc = control(menu, "IDD_GAME_OPTIONS_DIALOG")
    var save = control(menu, "IDD_SAVE_GAME_DIALOG")
    var load_panel = control(menu, "IDD_LOAD_GAME_DIALOG")
    var modal = control(menu, "SaveModal")
    var slot = "Prompt Resaved" if resaved else ("Prompt Summary" if summary else "Prompt Pending")
    match phase:
        0:
            if not ready(control(battle, "choice_button_right")): return false
            original = captions(battle)
            original_planets = planet_labels(instance)
            root.get_texture().get_image().save_png(OUTPUT + "/pending-before.png")
            key(KEY_ESCAPE); phase = 1
        1:
            if not ready(control(esc, "IDC_SAVE_GAME")) or not ready(control(esc, "IDC_LOAD_GAME")): return false
            if click(esc, "IDC_SAVE_GAME"): phase = 2
        2:
            var name = control(save, "SaveName")
            if name != null and name.is_visible_in_tree():
                name.text = slot
                if click(save, "IDC_SAVE_GAME_BUTTON"): phase = 3
        3:
            var caption = control(modal, "IDC_CAPTION")
            if caption != null and caption.is_visible_in_tree() and caption.get_meta("save_caption", "") == "Game Saved":
                if click(modal, "IDC_DIALOG_BOX_BUTTON_LEFT"): phase = 4
        4:
            if click(esc, "IDC_LOAD_GAME"): phase = 5
        5:
            var rows = control(load_panel, "IDC_SAVE_GAME_LIST")
            if rows == null: return false
            for row in range(rows.item_count):
                if rows.get_item_text(row) == slot:
                    var point = rows.get_global_rect().position + rows.get_item_rect(row).get_center()
                    for pressed in [true, false]:
                        var event = InputEventMouseButton.new()
                        event.position = point
                        event.global_position = point
                        event.button_index = MOUSE_BUTTON_LEFT
                        event.pressed = pressed
                        Input.parse_input_event(event)
                    phase = 6
                    break
        6:
            if click(load_panel, "IDC_LOAD_GAME_BUTTON"): phase = 7
        7:
            if menu != null and not menu.visible:
                if not ready(control(battle, "IDC_CONTINUE_BUTTON" if summary else "choice_button_right")): return false
                restored = captions(battle)
                var restored_planets = planet_labels(instance)
                roundtrips.append({"summary": summary, "before": original, "after": restored,
                    "planets_before": original_planets, "planets_after": restored_planets})
                if original.is_empty() or restored != original: finish("restored prompt captions differ"); return false
                if original_planets.is_empty() or restored_planets != original_planets:
                    finish("planet discovery presentation changed after load"); return false
                var restored_image = "/resaved-summary-restored.png" if resaved else ("/summary-restored.png" if summary else "/pending-restored.png")
                root.get_texture().get_image().save_png(OUTPUT + restored_image)
                if summary and not resaved:
                    resaved = true; original = restored; original_planets = restored_planets
                    key(KEY_ESCAPE); phase = 1; return false
                if click(battle, "IDC_CONTINUE_BUTTON" if summary else "choice_button_right"):
                    phase = 9 if summary else 8
                    quiet_since = elapsed
        8:
            if ready(control(battle, "IDC_CONTINUE_BUTTON")):
                summary = true
                original = captions(battle)
                original_planets = planet_labels(instance)
                root.get_texture().get_image().save_png(OUTPUT + "/summary-before.png")
                key(KEY_ESCAPE); phase = 1
        9:
            if battle != null and battle.is_visible_in_tree():
                if elapsed - quiet_since > 1: finish("acknowledged summary reappeared"); return false
            elif elapsed - quiet_since > 4:
                finish("")
    return false
'''.replace("TRACE", json.dumps((directory / "trace.json").as_posix())).replace(
            "OUTPUT", json.dumps(directory.as_posix()))
        result, data = self.run_viewer(directory, driver, qualified_campaign_arguments("prompt-save"))
        self.assertEqual(result.returncode, 0, data.get("failure") or (directory / "report-0.log").read_text(encoding="utf-8"))
        self.assertTrue((directory / "trace.json").is_file(), data.get("failure"))
        trace = json.loads((directory / "trace.json").read_text(encoding="utf-8"))
        self.assertEqual(result.returncode, 0, trace)
        self.assertEqual(trace["error"], "")
        self.assertEqual([row["summary"] for row in trace["roundtrips"]], [False, True, True])
        for row in trace["roundtrips"]:
            self.assertTrue(row["before"])
            self.assertEqual(row["before"], row["after"])
            self.assertTrue(row["planets_before"])
            self.assertEqual(row["planets_before"], row["planets_after"])
        self.assertEqual(data["save_controls"]["saved"], 3)
        self.assertEqual(data["save_controls"]["loaded"], 3)
        self.assertEqual(data["save_controls"]["world_leaks"], 0)
        self.assertEqual(data["battle_dialog"]["phase"], "hidden")
        self.assertEqual(data["battle_dialog"]["choices"], 2, "one auto resolve and one summary acknowledgement")
        self.assertEqual(data["failure"], "")
        for name in ("pending-before", "pending-restored", "summary-before", "summary-restored", "resaved-summary-restored"):
            self.assertTrue((directory / (name + ".png")).is_file())
        print("prompt save captures:", directory)

    def test_begin_writes_prebattle_autosave_listed_in_load(self):
        """WGS-99/142: Begin on the pending space battle writes the reserved autosave before the
        child; the Escape menu's Load list then shows it. Legacy #10366: loading it from there returns
        to the open choice with working buttons, and Begin starts the battle again."""
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-prebattle-autosave-"))
        saves = directory / "saves"
        driver = r'''extends SceneTree
var instance
var elapsed = 0.0
var beat = 0.0
var phase = 0
var rows = []
var last_escape = 0.0
var begun_at = 0.0
var loaded_at = 0.0
var open_since = 0.0
func _initialize():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func key(code):
    for pressed in [true, false]:
        var event = InputEventKey.new()
        event.keycode = code
        event.pressed = pressed
        Input.parse_input_event(event)
func control(parent, name):
    return null if parent == null else parent.find_child(name, true, false)
func ready(node):
    return node != null and node.is_visible_in_tree() and not node.is_disabled()
func click(parent, name):
    var node = control(parent, name)
    if not ready(node): return false
    for pressed in [true, false]:
        var event = InputEventMouseButton.new()
        event.position = node.get_global_rect().get_center()
        event.global_position = event.position
        event.button_index = MOUSE_BUTTON_LEFT
        event.pressed = pressed
        Input.parse_input_event(event)
    return true
func finish(error):
    var file = FileAccess.open(TRACE, FileAccess.WRITE)
    file.store_string(JSON.stringify({"error": error, "phase": phase, "rows": rows}))
    file.close()
    instance.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit(0 if error == "" else 2)
func _process(delta):
    elapsed += delta
    beat += delta
    if elapsed > 300: finish("prebattle autosave timed out"); return false
    if beat < 0.2: return false
    beat = 0
    var battle = control(instance, "CampaignBattleDialog")
    var menu = control(instance, "GalacticSaveMenu")
    var esc = control(menu, "IDD_GAME_OPTIONS_DIALOG")
    var load_panel = control(menu, "IDD_LOAD_GAME_DIALOG")
    match phase:
        0:
            if not ready(control(battle, "choice_button_left")): return false
            if FileAccess.file_exists(SAVES + "/Auto Save.eawrsave"): finish("autosave exists before Begin"); return false
            if click(battle, "choice_button_left"): phase = 1; begun_at = elapsed
        1:
            # Escape is refused while the battle's loading state is still shown: wait for the ready child.
            if FileAccess.file_exists(SAVES + "/Auto Save.eawrsave") and instance.find_child("CampaignSpaceBattleReady", true, false) != null:
                key(KEY_ESCAPE); phase = 2; last_escape = elapsed
            elif elapsed - begun_at > 60: finish("Begin never wrote the autosave")
        2:
            # SK-ARR-06: the arrival cinematic that opens the battle ignores Escape; press it again until the menu is up.
            if esc != null and esc.is_visible_in_tree():
                if click(esc, "IDC_LOAD_GAME"): phase = 3
            elif elapsed - begun_at > 120: finish("the Escape menu never opened after the arrival")
            elif elapsed - last_escape > 1.0:
                key(KEY_ESCAPE); last_escape = elapsed
        3:
            var list = control(load_panel, "IDC_SAVE_GAME_LIST")
            if list != null and list.is_visible_in_tree() and list.item_count > 0:
                for i in list.item_count: rows.append(list.get_item_text(i))
                for i in list.item_count:
                    if "auto" in list.get_item_text(i).to_lower():
                        list.select(i)
                        list.item_selected.emit(i)
                        phase = 4
            else:
                # The click can land while the battle layer still owns the pointer: press Load again.
                click(esc, "IDC_LOAD_GAME")
        4:
            if click(load_panel, "IDC_LOAD_GAME_BUTTON"): phase = 5; loaded_at = elapsed
        5:
            # The open choice on the galaxy, held for a while: a replayed Begin would close it within a few ticks.
            var open = ready(control(battle, "choice_button_left")) and ready(control(battle, "choice_button_right")) \
                and instance.find_child("CampaignSpaceBattleReady", true, false) == null
            if not open: open_since = 0.0
            elif open_since == 0.0: open_since = elapsed
            elif elapsed - open_since > 8.0 and click(battle, "choice_button_left"): phase = 6; begun_at = elapsed
            if elapsed - loaded_at > 90: finish("the loaded autosave never offered the choice")
        6:
            if instance.find_child("CampaignSpaceBattleReady", true, false) != null: finish("")
            elif elapsed - begun_at > 90: finish("Begin after the load never started the battle")
    return false
'''.replace("TRACE", json.dumps((directory / "trace.json").as_posix())).replace("SAVES", json.dumps(saves.as_posix()))
        result, data = self.run_viewer(directory, driver, qualified_campaign_arguments("prompt-save") + [
            "--eawr-galactic-save-dir", str(saves)])
        self.assertTrue((directory / "trace.json").is_file(), data.get("failure"))
        trace = json.loads((directory / "trace.json").read_text(encoding="utf-8"))
        self.assertEqual(trace["error"], "", trace)
        self.assertTrue((saves / "Auto Save.eawrsave").is_file())
        self.assertTrue(any("auto" in row.lower() for row in trace["rows"]), trace["rows"])
        self.assertEqual(data["failure"], "")
        # SK-ARR-06 / F3: the arrival dropped the Escape pressed during it, and dropping did not unfocus the battle camera
        # (nothing refocuses it afterwards, so camera input would stay dead once the arrival ended).
        arrival = data["arrival_cinematic"]
        self.assertGreaterEqual(arrival["starts"], 1, arrival)
        self.assertGreater(arrival["dropped_events"], 0, arrival)
        self.assertEqual(arrival["focus_losses"], 0, arrival)
        print("prebattle autosave rows:", trace["rows"], directory)


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT and os.environ.get("EAWR_JOB_MOD_SAVE_KEY")
                     and os.environ.get("EAWR_REMAKE_MOD_ROOT"),
                     "requires installed mod profile supplied by the rig job")
class GalacticModSaveRuntime(unittest.TestCase):
    setUpClass = classmethod(GalacticSaveRuntime.setUpClass.__func__)
    run_viewer = GalacticSaveRuntime.run_viewer

    def test_mod_roundtrip_and_stock_confirmation(self):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-mod-save-"))
        saves = directory / "saves"
        saves.mkdir()
        profile = directory / "profile.json"
        key = os.environ["EAWR_JOB_MOD_SAVE_KEY"]
        mod_root = pathlib.Path(os.environ["EAWR_REMAKE_MOD_ROOT"])
        self.assertTrue(mod_root.is_dir(), "the selected host has the requested mod")
        profile.write_text(json.dumps({"format": "eawr-mod-profile", "version": 1,
            "id": "save-regression", "name": "Save regression", "layers": [{"key": key, "root": str(mod_root)}],
            "order_source": "player"}), encoding="utf-8")
        common = '''extends SceneTree
var elapsed = 0.0
var beat = 0.0
var phase = 0
var instance
var no_returned = false
var cancel_returned = false
func _initialize():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func key(code):
    for pressed in [true, false]:
        var event = InputEventKey.new()
        event.keycode = code
        event.pressed = pressed
        Input.parse_input_event(event)
func click(node, point = Vector2.ZERO):
    if point == Vector2.ZERO: point = node.get_global_rect().get_center()
    for pressed in [true, false]:
        var event = InputEventMouseButton.new()
        event.position = point
        event.global_position = point
        event.button_index = MOUSE_BUTTON_LEFT
        event.pressed = pressed
        Input.parse_input_event(event)
func visible_node(parent, id):
    if parent == null: return null
    if parent.name == id and parent is Control and parent.is_visible_in_tree(): return parent
    for child in parent.get_children():
        var found = visible_node(child, id)
        if found != null: return found
    return null
func button(parent, id):
    var node = visible_node(parent, id)
    if node == null or node.disabled: return false
    click(node)
    return true
func select_saved(panel):
    var list = visible_node(panel, "IDC_SAVE_GAME_LIST")
    if list == null: return false
    for i in list.item_count:
        if list.get_item_text(i) == "Mod Roundtrip":
            click(list, list.global_position + list.get_item_rect(i).get_center())
            return true
    return false
func all_text(parent):
    var result = ""
    if parent == null: return result
    if parent is Control and parent.is_visible_in_tree():
        if parent.has_meta("save_caption"):
            result += str(parent.get_meta("save_caption")) + "\\n"
        elif parent.has_method("get_text"):
            result += str(parent.get_text()) + "\\n"
    for child in parent.get_children(): result += all_text(child)
    return result
func capture(name, after = Callable()):
    # SceneTree._process must return false synchronously: yielding from it
    # ends the loop. Capture and any following click after this frame draws.
    var after_draw = func():
        root.get_texture().get_image().save_png(OUTPUT + "/" + name + ".png")
        if after.is_valid(): after.call()
    RenderingServer.frame_post_draw.connect(after_draw, CONNECT_ONE_SHOT)
func finish(error, result = ""):
    if error != "": capture("driver-failure", func(): finish_now(error, result))
    else: finish_now(error, result)
func finish_now(error, result):
    var file = FileAccess.open(OUTPUT + "/trace.json", FileAccess.WRITE)
    file.store_string(JSON.stringify({"error": error, "phase": phase, "no_returned": no_returned, "cancel_returned": cancel_returned, "result": result}))
    file.close()
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit(0 if error == "" else 2)
'''
        saving = common + '''func _process(delta):
    elapsed += delta
    beat += delta
    if elapsed > 600: finish("mod roundtrip timed out at " + str(phase)); return false
    if elapsed < 25.0 or beat < 0.15: return false
    beat = 0
    var menu = instance.find_child("GalacticSaveMenu", true, false)
    var esc = visible_node(menu, "IDD_GAME_OPTIONS_DIALOG")
    var save = visible_node(menu, "IDD_SAVE_GAME_DIALOG")
    var load_panel = visible_node(menu, "IDD_LOAD_GAME_DIALOG")
    match phase:
        0:
            key(KEY_ESCAPE); phase = 1
        1:
            if esc == null: key(KEY_ESCAPE)
            elif button(esc, "IDC_SAVE_GAME"): phase = 2
        2:
            if save == null: return false
            save.find_child("SaveName", true, false).text = "Mod Roundtrip"
            if button(save, "IDC_SAVE_GAME_BUTTON"): phase = 3
        3:
            var text = all_text(menu)
            if text.contains("Game Saved"):
                phase = 31
                capture("mod-saved", func():
                    if button(menu, "IDC_DIALOG_BOX_BUTTON_LEFT"): phase = 4
                    else: finish("save acknowledgement button disappeared"))
            elif text.contains("EAWR-"): finish("mod save refused: " + text)
        4:
            if button(esc, "IDC_LOAD_GAME"): phase = 5
        5:
            if select_saved(load_panel): phase = 6
        6:
            if button(load_panel, "IDC_LOAD_GAME_BUTTON"): phase = 7
        7:
            if all_text(menu).contains("Load with your current mods?"): finish("equal mounted profile prompted"); return false
            if menu != null and not menu.visible:
                phase = 71
                capture("mod-restored", func(): finish("", "loaded"))
    return false
'''
        save_args = ["--eawr-galactic-save-dir", str(saves)]
        campaign = os.environ.get("EAWR_JOB_MOD_SAVE_CAMPAIGN", "Sandbox_Equal_Footing_Underworld")
        galaxy_args = ["--eawr-galactic", campaign, "--eawr-galactic-paused", "yes",
                       "--eawr-galactic-ai", "off", "--eawr-audio", "off"]
        mod_dir = directory / "mod"
        mod_dir.mkdir()
        result, report = self.run_viewer(mod_dir, saving.replace("OUTPUT", json.dumps(mod_dir.as_posix())),
            galaxy_args + save_args + ["--eawr-mod-profile", str(profile)])
        self.assertEqual(result.returncode, 0, report.get("failure") or result.stdout + result.stderr)
        self.assertEqual(report["save_controls"]["loaded"], 1)
        self.assertEqual(json.loads((mod_dir / "trace.json").read_text())["error"], "")
        raw = (saves / "Mod Roundtrip.eawrsave").read_bytes()
        position = 304
        description = None
        while position < len(raw):
            section, version, flags, reserved, size = struct.unpack_from("<HHHHQ", raw, position)
            position += 16
            if section == 12: description = raw[position:position + size]
            position += size
        self.assertIsNotNone(description, "the live modded save includes its mod description")
        self.assertIn(key.encode(), description, "the save records the mounted portable mod identity")

        mismatch = common + '''var frontend = FRONTEND
var cancelled_at = -1.0
func _process(delta):
    elapsed += delta
    beat += delta
    if elapsed > 600: finish("mismatch timed out at " + str(phase)); return false
    var menu = instance.find_child("GalacticSaveMenu", true, false)
    var panel = visible_node(instance, "IDD_LOAD_GAME_DIALOG")
    var text = all_text(instance)
    var right = visible_node(instance, "IDC_DIALOG_BOX_BUTTON_RIGHT")
    # Poll this short transition every frame, before the metadata worker can
    # replace the Cancel dialog with the mismatch prompt.
    if phase == 21:
        var cancel = visible_node(instance, "IDC_DIALOG_BOX_BUTTON_LEFT")
        # Front-end custom labels expose no GDScript get_text. At this
        # transition the one-button modal over the Load list is the check;
        # progress dialogs have no button and mismatch dialogs have two.
        if cancel != null and (text.contains("Checking saved mods") or (frontend and panel != null and right == null)):
            phase = 211
            capture("checking-cancel", func():
                click(cancel); cancelled_at = elapsed; phase = 22)
        elif text.contains("Load with your current mods?"):
            finish("checking dialog disappeared before Cancel could be clicked")
        return false
    if phase == 22:
        if panel != null and not text.contains("Checking saved mods") and elapsed - cancelled_at >= 3.0:
            cancel_returned = true
            capture("cancel-returned-to-list"); phase = 1
        return false
    if elapsed < 1.0 or beat < 0.15: return false
    beat = 0
    match phase:
        0:
            if frontend:
                if button(instance, "IDC_LOAD_GAME_MAIN"): phase = 1
            else:
                key(KEY_ESCAPE); phase = 10
        10:
            var esc = visible_node(menu, "IDD_GAME_OPTIONS_DIALOG")
            if esc == null: key(KEY_ESCAPE)
            elif button(esc, "IDC_LOAD_GAME"): phase = 1
        1:
            if select_saved(panel): phase = 2
        2:
            if button(panel, "IDC_LOAD_GAME_BUTTON"): phase = 3 if cancel_returned else 21
        5:
            if button(panel, "IDC_LOAD_GAME_BUTTON"): phase = 6
        3:
            if text.contains("Load with your current mods?") and right != null:
                phase = 31
                capture("prompt-no", func():
                    click(right); phase = 4)
        4:
            if panel != null and right == null:
                no_returned = true
                capture("returned-to-list"); phase = 41
        41:
            if select_saved(panel): phase = 5
        6:
            if text.contains("Load with your current mods?") and right != null:
                phase = 61
                capture("prompt-yes", func():
                    if button(instance, "IDC_DIALOG_BOX_BUTTON_LEFT"): phase = 7
                    else: finish("mismatch Yes button disappeared"))
        7:
            if (text.contains("EAWR-") or frontend) and right == null and visible_node(instance, "IDC_DIALOG_BOX_BUTTON_LEFT") != null:
                phase = 71
                capture("restore-refused", func(): finish("", "refused"))
            elif frontend and panel == null and instance.find_child("GalacticScenes", true, false) != null:
                phase = 71
                capture("restore-accepted", func(): finish("", "loaded"))
            elif not frontend and menu != null and not menu.visible:
                phase = 71
                capture("restore-accepted", func(): finish("", "loaded"))
    return false
'''
        for frontend in (False, True):
            run_dir = directory / ("front-end" if frontend else "in-campaign")
            run_dir.mkdir()
            driver = mismatch.replace("OUTPUT", json.dumps(run_dir.as_posix())).replace("FRONTEND", "true" if frontend else "false")
            arguments = ["--eawr-front-end", "--eawr-audio", "off"] if frontend else galaxy_args
            result, report = self.run_viewer(run_dir, driver, arguments + save_args)
            self.assertEqual(result.returncode, 0, report.get("failure") or result.stdout + result.stderr)
            trace = json.loads((run_dir / "trace.json").read_text())
            self.assertEqual(trace["error"], "")
            self.assertTrue(trace["cancel_returned"], "Cancel returns to the still-open list before restore")
            self.assertTrue(trace["no_returned"], "No returns to the still-open list")
            self.assertIn(trace["result"], ("loaded", "refused"), "Yes preserves actual restore admission")
            if not frontend and trace["result"] == "refused":
                self.assertEqual(report["save_controls"]["loaded"], 0, "refusal retains the running stock owner")
            for name in ("checking-cancel", "cancel-returned-to-list", "prompt-no", "returned-to-list", "prompt-yes"):
                self.assertTrue((run_dir / (name + ".png")).is_file())
        print("mod save and stock mismatch captures:", directory)


if __name__ == "__main__":
    unittest.main()
