"""GHUD-S11..13: mounted progress and campaign results with native input."""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

try:
    from . import test_viewer_planet_hud_runtime as support
except ImportError:
    import test_viewer_planet_hud_runtime as support


STATE_DRIVER = '''extends SceneTree
var started = 0.0
var state = 0
var disabled_case = %s
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func _process(delta):
    started += delta
    if started > 120.0:
        quit(1)
        return false
    var button = root.find_child("stay_out", true, false)
    if button == null or not button.is_visible_in_tree(): return false
    if state == 0 and started > 1.0:
        root.get_texture().get_image().save_png(%s + ("/disabled.png" if disabled_case else "/normal.png"))
        if disabled_case:
            var press = InputEventMouseButton.new()
            press.position = button.size / 2
            press.button_index = MOUSE_BUTTON_LEFT
            press.pressed = true
            button.emit_signal("gui_input", press)
        else:
            var move = InputEventMouseMotion.new()
            move.position = button.get_global_rect().get_center()
            move.global_position = move.position
            Input.parse_input_event(move)
        state = 1
    elif state == 1 and started > 2.0:
        root.get_texture().get_image().save_png(%s + ("/error.png" if disabled_case else "/hover.png"))
        if not disabled_case:
            var press = InputEventMouseButton.new()
            press.position = button.get_global_rect().get_center()
            press.global_position = press.position
            press.button_index = MOUSE_BUTTON_LEFT
            press.pressed = true
            Input.parse_input_event(press)
            state = 2
            return false
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    elif state == 2 and started > 3.0:
        root.get_texture().get_image().save_png(%s + "/pressed.png")
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
'''


DISABLED_PRESS = '            var press = InputEventMouseButton.new()\n            press.position = button.size / 2\n            press.button_index = MOUSE_BUTTON_LEFT\n            press.pressed = true\n            button.emit_signal("gui_input", press)'
DISABLED_HOVER = '            var move = InputEventMouseMotion.new()\n            move.position = button.get_global_rect().get_center()\n            move.global_position = move.position\n            Input.parse_input_event(move)'


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticBattleDialogRuntime(unittest.TestCase):
    def capture(self, fixture):
        return support.PlanetHudRuntime.capture(self, "synthetic", "--eawr-galactic-hud-fixture", fixture)

    @staticmethod
    def control(data, name):
        return next(row for row in data["battle_dialog"]["controls"] if row["name"] == name)

    def test_spectate_uses_the_authored_join_size_and_dispatches(self):
        prompt, capture = self.capture("battle-join")
        left, right, spectate = (self.control(prompt, name) for name in ("fight", "auto", "stay_out"))
        self.assertTrue(spectate["visible"])
        self.assertEqual(spectate["text"], "Stay out")
        lx, ly, lw, lh = left["rect"]
        rx, ry, rw, rh = right["rect"]
        sx, sy, sw, sh = spectate["rect"]
        self.assertAlmostEqual(sw, lw, delta=1)
        self.assertAlmostEqual(sh, lh, delta=1)
        self.assertAlmostEqual(sx + sw / 2, ((lx + lw / 2) + (rx + rw / 2)) / 2, delta=1)
        self.assertGreaterEqual(sy, max(ly + lh, ry + rh))
        self.assertTrue(capture.is_file())
        clicked = self.click("battle-join", spectate)
        self.assertEqual(clicked["battle_dialog"]["choices"], 1)

    def test_the_button_follows_the_chosen_state(self):
        # #9635: a seat that has not chosen has "Stay out" on its join prompt. #10375: a seat that watches has no prompt any
        # more; its galaxy's banner names the battle and carries the button "Watch battle" instead.
        staying, _ = self.capture("battle-join")
        out = self.control(staying, "stay_out")
        self.assertTrue(out["visible"])
        self.assertEqual(out["text"], "Stay out")
        watching, capture = self.capture("battle-join-spectating")
        self.assertFalse(any(row["visible"] for row in watching["battle_dialog"]["controls"]), "the prompt is gone")
        banner = watching["pause_banner"]
        self.assertEqual(banner["paused_banner"]["text"], "Battle in progress: Synthetic Alpha")
        self.assertTrue(banner["resume_enabled"])
        self.assertEqual(banner["resume_presses"], 0)
        self.assertTrue(capture.is_file())
        clicked = self.click("battle-join-spectating", {"rect": banner["resume_rect"]})
        self.assertEqual(clicked["pause_banner"]["resume_presses"], 1)
        # The press asks for the battle: it answers no prompt and does not resume the held galaxy as "Resume Game" would.
        # (What the press opens needs a running battle: test_viewer_galactic_spectate_lan_runtime.)
        self.assertEqual(clicked["battle_dialog"]["choices"], 0)
        self.assertTrue(clicked["paused"])

    def test_stay_out_button_states_at_16_9_and_21_9(self):
        # #9635 four-state pictures: default, hover, pressed, and the disabled press (error) of the prompt's button, in a real
        # 1600x900 (16:9) and a real 1680x720 (21:9) window. A seat that watches has the galaxy's "Watch battle" instead
        # (#10375), which is never disabled while it is offered.
        from PIL import Image
        for fixture, name in (("battle-join", "stay_out"), ("battle-join-spectating", "EawrResumeGame")):
            for resolution in ((1600, 900), (1680, 720)):
                for disabled in (False, True) if name == "stay_out" else (False,):
                    with self.subTest(fixture=fixture, resolution=resolution, disabled=disabled):
                        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-stayout-%s-%sx%s-" % (fixture, *resolution)))
                        driver, report = directory / "driver.gd", directory / "report.json"
                        target = json.dumps(str(directory).replace("\\", "/"))
                        driver.write_text((STATE_DRIVER % ("true" if disabled else "false", target, target, target))
                                          .replace('"stay_out"', json.dumps(name)), encoding="utf-8")
                        command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "%sx%s" % resolution,
                                   "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                                   "--eawr-galactic", "synthetic", "--eawr-galactic-hud-fixture",
                                   fixture + ("-disabled" if disabled else ""),
                                   "--eawr-game-root", support.GAME_ROOT, "--eawr-galactic-paused", "yes",
                                   "--eawr-report", str(report)]
                        result = subprocess.run(command, cwd=support.ROOT, capture_output=True, text=True, timeout=300)
                        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                        data = json.loads(report.read_text(encoding="utf-8"))
                        dialog = data["battle_dialog"]
                        if name == "stay_out":
                            button = self.control(data, name)
                            self.assertTrue(button["visible"])
                            self.assertEqual(button["text"], "Stay out")
                            x, y, width, height = button["rect"]
                        else:
                            banner = data["pause_banner"]
                            self.assertEqual(banner["paused_banner"]["text"], "Battle in progress: Synthetic Alpha")
                            self.assertTrue(banner["resume_enabled"])
                            x, y, width, height = banner["resume_rect"]
                            self.assertGreater(width, 0)
                            self.assertGreater(height, 0)
                            self.assertGreaterEqual(x, 0)
                            self.assertGreaterEqual(y, 0)
                        self.assertLessEqual(x + width, resolution[0])
                        self.assertLessEqual(y + height, resolution[1])
                        if disabled:
                            self.assertGreater(dialog["dead_presses"], 0)
                        for state in (("disabled", "error") if disabled else ("normal", "hover", "pressed")):
                            with Image.open(directory / (state + ".png")) as image:
                                self.assertEqual(image.size, resolution)
                        print("Stay-out state captures:", fixture, resolution, directory)

    def test_pending_retreat_states_at_both_aspects(self):
        from PIL import Image
        for resolution in ((1600, 900), (1680, 720)):
            # #10517: the zero-unit cases beside the ordinary two: a side that can only forfeit (offered), and one with nothing at all.
            for fixture, disabled in (("battle-retreat", False), ("battle-retreat-forfeit", False),
                                      ("battle-retreat-disabled", True), ("battle-retreat-empty", True)):
                with self.subTest(resolution=resolution, fixture=fixture):
                    directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-pending-retreat-"))
                    driver, report = directory / "driver.gd", directory / "report.json"
                    target = json.dumps(str(directory).replace("\\", "/"))
                    driver.write_text((STATE_DRIVER % ("true" if disabled else "false", target, target, target))
                                      .replace('"stay_out"', '"pending_retreat"')
                                      .replace(DISABLED_PRESS, DISABLED_HOVER), encoding="utf-8")
                    command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "%sx%s" % resolution,
                               "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                               "--eawr-galactic", "synthetic", "--eawr-galactic-hud-fixture",
                               fixture,
                               "--eawr-game-root", support.GAME_ROOT, "--eawr-galactic-paused", "yes",
                               "--eawr-report", str(report)]
                    result = subprocess.run(command, cwd=support.ROOT, capture_output=True, text=True, timeout=300)
                    (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    button = self.control(json.loads(report.read_text(encoding="utf-8")), "pending_retreat")
                    self.assertTrue(button["visible"])
                    self.assertEqual(button["text"], "Retreat")
                    self.assertEqual(button["disabled"], disabled)
                    for state in (("disabled", "error") if disabled else ("normal", "hover", "pressed")):
                        with Image.open(directory / (state + ".png")) as image:
                            self.assertEqual(image.size, resolution)
                    print("Pending retreat captures:", resolution, directory)

    def test_retreat_hangs_where_stay_out_does(self):
        """#10801: the battle prompt's Retreat and the join prompt's "Stay out" share one place under the shell, with the
        stock HUD art and, on a mod host, the mod's, at 16:9 and 16:10. The pictures are all taken before the check."""
        mod_root = os.environ.get("EAWR_REMAKE_MOD_ROOT")
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-retreat-place-"))
        driver = directory / "driver.gd"
        rects = {}
        for mod in (None, mod_root) if mod_root else (None,):
            for resolution in ((1280, 720), (1920, 1080), (1680, 1050)):
                for fixture, name in (("battle-retreat", "pending_retreat"), ("battle-join", "stay_out")):
                    key = (bool(mod), resolution, name)
                    tag = "%s-%sx%s-%s" % ("mod" if mod else "stock", *resolution, name)
                    report = directory / (tag + ".json")
                    driver.write_text('''extends SceneTree
var started = 0.0
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func _process(delta):
    started += delta
    var button = root.find_child("%s", true, false)
    if (button == null or not button.is_visible_in_tree()) and started < 120.0: return false
    if started < 1.5: return false
    root.get_texture().get_image().save_png(%s)
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
    return false
''' % (name, json.dumps(str(directory / (tag + ".png")).replace("\\", "/"))), encoding="utf-8")
                    command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "%sx%s" % resolution,
                               "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                               "--eawr-galactic", "synthetic", "--eawr-galactic-hud-fixture", fixture,
                               "--eawr-game-root", support.GAME_ROOT, "--eawr-galactic-paused", "yes",
                               "--eawr-report", str(report)]
                    if mod:
                        command += ["--eawr-mod-root", mod]
                    result = subprocess.run(command, cwd=support.ROOT, capture_output=True, text=True, timeout=300)
                    (directory / (tag + ".log")).write_text(result.stdout + result.stderr, encoding="utf-8")
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    dialog = json.loads(report.read_text(encoding="utf-8"))["battle_dialog"]
                    rects[key] = next(row for row in dialog["controls"] if row["name"] == name)["rect"]
        print("Retreat placement captures:", directory, rects)
        for (mod, resolution, name), rect in rects.items():
            if name == "pending_retreat":
                with self.subTest(mod=mod, resolution=resolution):
                    for got, wanted in zip(rect, rects[(mod, resolution, "stay_out")]):
                        self.assertAlmostEqual(got, wanted, delta=1.0)

    def test_pending_retreat_click_issues_exactly_one_order(self):
        # #9634: a real press and release on the enabled button dispatches exactly one retreat (the repeat
        # press is latched in dispatch_battle_choice, covered by the dialog model tests). The disabled button never dispatches.
        prompt, _ = self.capture("battle-retreat")
        button = self.control(prompt, "pending_retreat")
        self.assertTrue(button["visible"])
        self.assertFalse(button["disabled"])
        clicked = self.click("battle-retreat", button)
        self.assertEqual(clicked["battle_dialog"]["choices"], 1)
        refused_prompt, _ = self.capture("battle-retreat-disabled")
        refused = self.click("battle-retreat-disabled", self.control(refused_prompt, "pending_retreat"))
        self.assertEqual(refused["battle_dialog"]["choices"], 0)

    def test_pending_retreat_button_follows_the_solo_tweak(self):
        # DEV-43: with the tweak on the prompt carries the button; with it off the button is not drawn at all.
        shown, _ = self.capture("battle-retreat")
        self.assertTrue(self.control(shown, "pending_retreat")["visible"])
        hidden, _ = self.capture("battle-retreat-off")
        self.assertFalse(self.control(hidden, "pending_retreat")["visible"])

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_ROOT"), "requires a mod host (--NeedsMod)")
    def test_spectate_stock_and_mod_at_wide_aspects(self):
        from PIL import Image, ImageChops
        for mod in (None, os.environ["EAWR_REMAKE_MOD_ROOT"]):
            for resolution in ((1280, 720), (1680, 720)):
              normal_button = None
              for disabled in (False, True):
                with self.subTest(mod=mod, resolution=resolution, disabled=disabled):
                    directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-spectate-states-"))
                    driver, report = directory / "driver.gd", directory / "report.json"
                    target = json.dumps(str(directory).replace("\\", "/"))
                    driver.write_text('''extends SceneTree
var started = 0.0
var state = 0
var disabled_case = %s
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func _process(delta):
    started += delta
    if started > 120.0:
        quit(1)
        return false
    var button = root.find_child("stay_out", true, false)
    if button == null or not button.is_visible_in_tree(): return false
    if state == 0 and started > 1.0:
        root.get_texture().get_image().save_png(%s + ("/disabled.png" if disabled_case else "/normal.png"))
        if disabled_case:
            var press = InputEventMouseButton.new()
            press.position = button.size / 2
            press.button_index = MOUSE_BUTTON_LEFT
            press.pressed = true
            button.emit_signal("gui_input", press)
        else:
            var move = InputEventMouseMotion.new()
            move.position = button.get_global_rect().get_center()
            move.global_position = move.position
            Input.parse_input_event(move)
        state = 1
    elif state == 1 and started > 2.0:
        root.get_texture().get_image().save_png(%s + ("/error.png" if disabled_case else "/hover.png"))
        if not disabled_case:
            var press = InputEventMouseButton.new()
            press.position = button.get_global_rect().get_center()
            press.global_position = press.position
            press.button_index = MOUSE_BUTTON_LEFT
            press.pressed = true
            Input.parse_input_event(press)
            state = 2
            return false
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    elif state == 2 and started > 3.0:
        root.get_texture().get_image().save_png(%s + "/pressed.png")
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''' % ("true" if disabled else "false", target, target, target), encoding="utf-8")
                    command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "%sx%s" % resolution,
                               "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                               "--eawr-galactic", "synthetic", "--eawr-galactic-hud-fixture",
                               "battle-join-disabled" if disabled else "battle-join",
                               "--eawr-game-root", support.GAME_ROOT, "--eawr-galactic-paused", "yes",
                               "--eawr-report", str(report)]
                    if mod:
                        command += ["--eawr-mod-root", mod]
                    result = subprocess.run(command, cwd=support.ROOT, capture_output=True, text=True, timeout=300)
                    (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    dialog = json.loads(report.read_text(encoding="utf-8"))["battle_dialog"]
                    button = next(row for row in dialog["controls"] if row["name"] == "stay_out")
                    self.assertTrue(button["visible"])
                    if disabled:
                        self.assertGreater(dialog["dead_presses"], 0)
                    for state in (("disabled", "error") if disabled else ("normal", "hover", "pressed")):
                        with Image.open(directory / (state + ".png")) as image:
                            self.assertEqual(image.size, resolution)
                            if state in ("normal", "disabled"):
                                x, y, width, height = button["rect"]
                                crop = image.convert("RGB").crop((round(x), round(y), round(x + width), round(y + height)))
                                if state == "normal":
                                    normal_button = crop
                                else:
                                    self.assertIsNotNone(normal_button)
                                    self.assertIsNotNone(ImageChops.difference(normal_button, crop).getbbox(),
                                                         "The stay-out button's normal and disabled states must look different")
                    print("Spectate state captures:", directory)

    def click(self, fixture, row, retry=False, wheel=False, before=None, resize=None, overlap=False):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-battle-dialog-"))
        report, capture, driver = (directory / name for name in ("report.json", "capture.png", "driver.gd"))
        x, y, w, h = row["rect"]
        before_code = ""
        if resize:
            before_code = '''    if elapsed > 0.6 and not prepared:
        prepared = true
        root.size = Vector2i(%s, %s)
''' % resize
        if before:
            bx, by, bw, bh = before["rect"]
            before_code = '''    if elapsed > 0.6 and not prepared:
        prepared = true
        for pressed in [true, false]:
            var event = InputEventMouseButton.new()
            event.position = Vector2(%s, %s)
            event.global_position = event.position
            event.button_index = MOUSE_BUTTON_LEFT
            event.pressed = pressed
            Input.parse_input_event(event)
''' % (bx + bw / 2, by + bh / 2)
        driver.write_text('''extends SceneTree
var elapsed = 0.0
var sent = 0
var prepared = false
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
%s
func _process(delta):
    elapsed += delta
%s
    if elapsed > 1.0 + sent * 0.7 and sent < %s:
        sent += 1
        for pressed in [true, false]:
            var event = InputEventMouseButton.new()
            event.position = Vector2(%s, %s)
            event.global_position = event.position
            event.button_index = %s
            event.pressed = pressed
            Input.parse_input_event(event)
    if elapsed > 2.0:
        root.get_texture().get_image().save_png(%s)
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''' % (('''    var overlay = ColorRect.new()
    overlay.name = "SyntheticFleetOverlay"
    overlay.color = Color(0, 1, 0, 1)
    overlay.mouse_filter = Control.MOUSE_FILTER_IGNORE
    overlay.z_as_relative = false
    overlay.z_index = 100
    current_scene.find_child("CampaignBattleDialog", true, false).get_parent().add_child(overlay)
    overlay.position = Vector2(%s, %s)
    overlay.size = Vector2(%s, %s)
''' % (x, y, w, h)) if overlap else "", before_code, 0 if resize else 2 if retry else 1, x + w / 2, y + h / 2,
       "MOUSE_BUTTON_WHEEL_DOWN" if wheel else "MOUSE_BUTTON_LEFT",
       json.dumps(str(capture).replace("\\", "/"))), encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "synthetic", "--eawr-galactic-hud-fixture", fixture,
            "--eawr-game-root", support.GAME_ROOT, "--eawr-galactic-paused", "yes",
            "--eawr-report", str(report)], cwd=support.ROOT, capture_output=True, text=True, timeout=300)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        if overlap:
            from PIL import Image
            image = Image.open(capture).convert("RGB")
            region = image.crop((int(x + w * .2), int(y + h * .2), int(x + w * .8), int(y + h * .8)))
            green = sum(g > 250 and r < 5 and b < 5 for r, g, b in region.getdata())
            self.assertLess(green, region.width * region.height * .01,
                            "fleet overlay at drag-preview depth covers the pending button")
        self.assertEqual(data["map_input"]["selected"], 101, "modal input leaked to galaxy")
        return data

    def test_retained_invasion_offer_native_buttons(self):
        candidate, _ = self.capture("battle-invasion-candidate")
        self.assertFalse(self.control(candidate, "IDC_LAND_INVADE_BUTTON")["visible"])
        admitted, _ = self.capture("battle-invasion")
        invade = self.control(admitted, "IDC_LAND_INVADE_BUTTON")
        self.assertTrue(invade["visible"])
        self.assertFalse(invade["disabled"])
        accepted = self.click("battle-invasion", invade)
        self.assertEqual(accepted["battle_dialog"]["phase"], "hidden")
        self.assertEqual(accepted["battle_dialog"]["choices"], 1)
        returned = self.click("battle-invasion", self.control(admitted, "IDC_CONTINUE_BUTTON"))
        self.assertEqual(returned["battle_dialog"]["phase"], "hidden")
        self.assertEqual(returned["battle_dialog"]["choices"], 1)

    def keyboard_camera(self, fixture, key="KEY_NONE", prompt_point=(0, 0), home=False, zoom=False):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-pending-camera-"))
        report, capture, driver = (directory / name for name in ("report.json", "capture.png", "driver.gd"))
        driver.write_text('''extends SceneTree
var elapsed = 0.0
var stage = 0
var scrolling_sent = false
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func key_event(code, pressed):
    var event = InputEventKey.new()
    event.keycode = code
    event.physical_keycode = code
    event.pressed = pressed
    Input.parse_input_event(event)
func _process(delta):
    elapsed += min(delta, 0.1)
    if elapsed > 0.6 and stage == 0:
        stage = 1
        key_event(%s, true)
    if elapsed > 0.8 and not scrolling_sent and %s:
        scrolling_sent = true
        var event = InputEventMouseButton.new()
        event.position = Vector2(16, 350)
        event.global_position = event.position
        event.button_index = MOUSE_BUTTON_RIGHT
        event.pressed = true
        Input.parse_input_event(event)
    if elapsed > 0.9 and stage == 1:
        stage = 2
        var event = InputEventMouseMotion.new()
        event.position = Vector2(%s, %s)
        event.global_position = event.position
        event.relative = Vector2(1, 0)
        Input.parse_input_event(event)
    if elapsed > 1.3 and stage == 2:
        stage = 3
        key_event(%s, false)
    if elapsed > 1.6 and stage == 3:
        stage = 4
        if %s:
            for pressed in [true, false]:
                var reset = InputEventKey.new()
                reset.keycode = KEY_HOME
                reset.physical_keycode = KEY_HOME
                reset.ctrl_pressed = true
                reset.pressed = pressed
                Input.parse_input_event(reset)
        if %s:
            for pressed in [true, false]:
                var event = InputEventMouseButton.new()
                event.position = Vector2(16, 350)
                event.global_position = event.position
                event.button_index = MOUSE_BUTTON_WHEEL_UP
                event.pressed = pressed
                Input.parse_input_event(event)
    if elapsed > %s:
        root.get_texture().get_image().save_png(%s)
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''' % (key, "true" if zoom else "false", *prompt_point, key, "true" if home else "false",
       "true" if zoom else "false", 3.0 if zoom else 2.0,
       json.dumps(str(capture).replace("\\", "/"))), encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "synthetic", "--eawr-galactic-hud-fixture", fixture,
            "--eawr-game-root", support.GAME_ROOT, "--eawr-galactic-paused", "yes",
            "--eawr-lighting", "sh", "--eawr-report", str(report)],
            cwd=support.ROOT, capture_output=True, text=True, timeout=300)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(data["battle_dialog"]["choices"], 0)
        self.assertEqual(data["map_input"]["selected"], 101)
        self.assertEqual(data["battle_dialog"]["phase"], "choice" if fixture == "battle-choice" or fixture.startswith("battle-forecast-") else "progress")
        self.assertTrue(capture.is_file())
        print("pending camera capture:", capture)
        return data

    def test_pending_prompt_keeps_keyboard_camera_live(self):
        # WGUI-171: exercise the per-frame held state, including a blocked
        # mouse motion over the prompt between key press and key release.
        baseline = self.keyboard_camera("battle-choice")
        x, y, w, h = self.control(baseline, "fight")["rect"]
        point = (x + w / 2, y + h / 2)
        target = baseline["camera"]["target"]
        # WASD is an opt-in preset (camera_wasd off by default): the arrow keys are the always-bound pair.
        for key in ("KEY_RIGHT", "KEY_LEFT"):
            with self.subTest(key=key):
                moved = self.keyboard_camera("battle-choice", key, point)
                self.assertGreater(sum((a - b) ** 2 for a, b in zip(moved["camera"]["target"], target)), 1)
        reset = self.keyboard_camera("battle-choice", "KEY_RIGHT", point, home=True)
        for actual, expected in zip(reset["camera"]["target"], target):
            self.assertAlmostEqual(actual, expected, places=4)
        zoomed = self.keyboard_camera("battle-choice", "KEY_RIGHT", point, zoom=True)
        self.assertEqual(zoomed["flights"][0]["state"], "focused",
                         "blocked prompt motion left a mouse-scroll hold that suppresses wheel zoom")
        self.assertEqual(zoomed["flights"][0]["planet"], 101)
        modal = self.keyboard_camera("battle-progress", "KEY_RIGHT")
        for actual, expected in zip(modal["camera"]["target"], target):
            self.assertAlmostEqual(actual, expected, places=4)

    def pointer_camera(self, fixture, drag=True):
        """#7798: a middle-mouse drag and Ctrl+F while the prompt is up; returns the report and whether the finder opened."""
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-pending-pointer-"))
        report, capture, driver, facts = (directory / name for name in ("report.json", "capture.png", "driver.gd", "facts.json"))
        driver.write_text('''extends SceneTree
var elapsed = 0.0
var stage = 0
var finder_open = false
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func button(pressed):
    if not %s: return
    var event = InputEventMouseButton.new()
    event.position = Vector2(16, 350) # the left edge, clear of the prompt's strip
    event.global_position = event.position
    event.button_index = MOUSE_BUTTON_MIDDLE
    event.pressed = pressed
    Input.parse_input_event(event)
func drag(step):
    if not %s: return
    var event = InputEventMouseMotion.new()
    event.position = Vector2(16, 350 + 40 * step)
    event.global_position = event.position
    event.relative = Vector2(0, 40)
    Input.parse_input_event(event)
func _process(delta):
    elapsed += min(delta, 0.1)
    if elapsed > 0.6 and stage == 0:
        stage = 1
        button(true)
    if elapsed > 0.8 and stage == 1:
        stage = 2
        drag(1)
    if elapsed > 1.0 and stage == 2:
        stage = 3
        drag(2)
    if elapsed > 1.2 and stage == 3:
        stage = 4
        button(false)
    if elapsed > 1.5 and stage == 4:
        stage = 5
        var key = InputEventKey.new()
        key.keycode = KEY_F
        key.physical_keycode = KEY_F
        key.ctrl_pressed = true
        key.pressed = true
        Input.parse_input_event(key)
    if elapsed > 2.5 and stage == 5:
        stage = 6
        var edit = root.find_child("IDC_PLANET_SEARCH_TEXT", true, false)
        finder_open = edit != null and edit.is_visible_in_tree()
        var shell = root.find_child("PlanetSearch", true, false)
        FileAccess.open(%s, FileAccess.WRITE).store_string(JSON.stringify({"finder": finder_open,
            "shell": shell != null, "shell_visible": shell != null and shell.is_visible_in_tree(), "edit": edit != null}))
        root.get_texture().get_image().save_png(%s)
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''' % (*(("true" if drag else "false"),) * 2, json.dumps(str(facts).replace("\\", "/")),
       json.dumps(str(capture).replace("\\", "/"))), encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "synthetic", "--eawr-galactic-hud-fixture", fixture,
            "--eawr-game-root", support.GAME_ROOT, "--eawr-galactic-paused", "yes",
            "--eawr-lighting", "sh", "--eawr-report", str(report)],
            cwd=support.ROOT, capture_output=True, text=True, timeout=300)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        print("pending pointer capture:", capture)
        found = json.loads(facts.read_text(encoding="utf-8"))
        print("pending pointer facts:", found)
        return json.loads(report.read_text(encoding="utf-8")), found["finder"]

    def test_pending_prompt_keeps_middle_mouse_drag_live(self):
        # #7798: the pending CHOICE leaves the middle-mouse camera drag working; a result phase still blocks it. The finder
        # needs a real campaign's dialog layer (the synthetic fixture has none): its gate is the unit-tested blocks_camera().
        def travel(fixture):
            still, _ = self.pointer_camera(fixture, drag=False)
            dragged, _ = self.pointer_camera(fixture, drag=True)
            return sum((a - b) ** 2 for a, b in zip(dragged["camera"]["target"], still["camera"]["target"]))
        self.assertGreater(travel("accessible"), 1e-6, "control: the drag must pan without a prompt, or this probe proves nothing")
        self.assertGreater(travel("battle-choice"), 1e-6, "middle-mouse drag must pan under the pending battle choice")
        self.assertLess(travel("battle-progress"), 1e-6, "a result phase still takes the whole input")

    def test_summary_returned_salvage_bounty(self):
        summary, capture = self.capture("battle-summary-bounty")
        self.assertTrue(capture.is_file())
        self.assertEqual(summary["battle_dialog"]["phase"], "summary")
        bounty = self.control(summary, "IDC_STATIC_BOUNTY")
        self.assertTrue(bounty["visible"])
        self.assertEqual(bounty["text"], "Salvage collected: $ 42")
        returned = self.click("battle-summary-bounty", self.control(summary, "IDC_CONTINUE_BUTTON"))
        self.assertEqual(returned["battle_dialog"]["phase"], "hidden")
        self.assertEqual(returned["battle_dialog"]["choices"], 1)

    def test_forecast_prompt(self):
        ordinary, _ = self.capture("battle-begin")
        for state in ("hidden", "waiting", "ready", "even", "reversal", "changed", "partial", "unknown", "no-count", "overflow"):
            with self.subTest(state=state):
                fixture = "battle-forecast-" + state
                data, _ = self.capture(fixture)
                dialog = data["battle_dialog"]
                self.assertEqual(dialog["forecast"], "hidden")
                if state == "hidden":
                    self.assertEqual(dialog, ordinary["battle_dialog"])
                button = self.control(data, "auto")
                self.assertEqual(button["disabled"], state == "waiting")
                self.assertFalse(self.control(data, "fight")["disabled"])
                self.assertEqual(button["rect"], self.control(ordinary, "auto")["rect"])
                x, y, w, h = button["rect"]
                hovered = self.keyboard_camera(fixture, "KEY_RIGHT", (x + w / 2, y + h / 2))
                self.assertEqual(hovered["battle_dialog"]["forecast"], state if state in ("hidden", "waiting") else "ready")
                clicked = self.click(fixture, button)["battle_dialog"]
                self.assertEqual(clicked["choices"], 0 if state == "waiting" else 1)
                if state == "changed":
                    self.assertIn("changed", clicked["prompt_notice"])
                    self.assertEqual(self.click(fixture, button, retry=True)["battle_dialog"]["phase"], "progress")
                elif state == "waiting":
                    self.assertEqual(self.click(fixture, self.control(data, "fight"))["battle_dialog"]["phase"], "hidden")
                else:
                    self.assertEqual(clicked["phase"], "progress")

    def test_pending_shell_variants_native_input(self):
        prompt, _ = self.capture("battle-choice")
        self.assertTrue(self.control(prompt, "fight")["disabled"])
        refused = self.click("battle-choice", self.control(prompt, "fight"))
        self.assertEqual(refused["battle_dialog"]["choices"], 0)
        chosen = self.click("battle-choice", self.control(prompt, "auto"))
        self.assertEqual(chosen["battle_dialog"]["phase"], "progress")
        self.assertEqual(chosen["battle_dialog"]["choices"], 1)
        refused = self.click("battle-refusal", self.control(prompt, "auto"))
        self.assertEqual(refused["battle_dialog"]["phase"], "choice")
        self.assertFalse(self.control(refused, "auto")["disabled"])
        self.assertFalse(any(row["name"] in ("retreat", "IDC_WITHDRAW_BUTTON") for row in refused["battle_dialog"]["controls"]))
        retried = self.click("battle-refusal", self.control(prompt, "auto"), retry=True)
        self.assertEqual(retried["battle_dialog"]["phase"], "progress")
        self.assertEqual(retried["battle_dialog"]["choices"], 2)
        self.assertEqual(prompt["battle_dialog"]["pending_shell"], "pending_battle_shell")
        self.assertEqual(prompt["battle_dialog"]["placement_seam"], "GHUD-S75")
        single, _ = self.capture("battle-single")
        self.assertEqual(single["battle_dialog"]["pending_shell"], "story_pending_battle_shell")
        self.assertFalse(any(row["name"] == "auto" for row in single["battle_dialog"]["controls"]))
        self.assertEqual(self.control(single, "fight")["text"], "Begin")
        begun = self.click("battle-single", self.control(single, "fight"))
        self.assertEqual(begun["battle_dialog"]["phase"], "hidden")
        self.assertEqual(begun["battle_dialog"]["choices"], 1)
        ordinary, _ = self.capture("battle-begin")
        begun = self.click("battle-begin", self.control(ordinary, "fight"))
        self.assertEqual(begun["battle_dialog"]["phase"], "hidden")
        self.assertEqual(begun["battle_dialog"]["choices"], 1)

    def check_land_prompt(self, fixture, shell, invader):
        """#14112: a waiting land conflict: Auto-Resolve, "Call off the attack" for the invader, no Begin, a silent advisor line."""
        data, capture = self.capture(fixture)
        dialog = data["battle_dialog"]
        print("Land prompt capture:", fixture, capture)
        self.assertEqual(dialog["phase"], "choice")
        self.assertEqual(dialog["pending_shell"], shell)
        self.assertEqual(dialog["forecast"], "hidden")
        self.assertEqual(dialog["prompt_notice"], "", "the player never reads why no fight can start")
        names = [row["name"] for row in dialog["controls"]]
        self.assertNotIn("fight", names, "a land prompt has no Begin")
        self.assertNotIn("fight_caption", names)
        for name in ("auto", "auto_caption", "pending_title", "pending_retreat"):
            self.assertEqual(names.count(name), 1, name)
        auto, caption = self.control(data, "auto"), self.control(data, "auto_caption")
        self.assertTrue(auto["visible"] and caption["visible"])
        self.assertFalse(auto["disabled"])
        ax, ay, aw, ah = auto["rect"]
        cx, cy, cw, ch = caption["rect"]
        self.assertGreater(cw, 0)
        self.assertGreaterEqual(cx, ax - 1, "the caption starts inside its button")
        self.assertLessEqual(cx + cw, ax + aw + 1, "the caption ends inside its button")
        self.assertTrue(ay <= cy + ch / 2 <= ay + ah, "the caption stands on its button")
        call_off = self.control(data, "pending_retreat")
        self.assertEqual(call_off["visible"], invader, "only the invader can call the attack off")
        if invader:
            self.assertEqual(call_off["text"], "Call off the attack")
            self.assertFalse(call_off["disabled"], "the Retreat option of space battles is off and does not matter")
            x, y, w, h = call_off["rect"]
            self.assertGreater(call_off["kit_text_width"], 0)
            self.assertGreaterEqual(w + 0.5, call_off["kit_text_width"], "the button is as wide as its text needs")
            self.assertAlmostEqual(x + w / 2, ax + aw / 2, delta=1.5)
            self.assertGreaterEqual(y, ay + ah)
            self.assertTrue(x >= 0 and x + w <= 1280 and y + h <= 720, "the button is on the screen")
        return data

    def test_land_prompt_choices(self):
        ordinary, _ = self.capture("battle-choice")
        land, _ = self.capture("battle-land")
        for side in ("invader", "defender"):
            with self.subTest(side=side):
                fixture = "battle-land-prompt-" + side
                data = self.check_land_prompt(fixture, "story_pending_battle_shell", side == "invader")
                self.assertEqual(self.control(data, "auto")["text"], self.control(ordinary, "auto")["text"])
                self.assertEqual(self.control(data, "auto_caption")["text"], self.control(ordinary, "auto_caption")["text"])
                self.assertEqual(self.control(data, "pending_title")["text"], self.control(land, "pending_title")["text"])
                resolved = self.click(fixture, self.control(data, "auto"))
                self.assertEqual(resolved["battle_dialog"]["choices"], 1)
                self.assertEqual(resolved["battle_dialog"]["phase"], "progress")
                if side == "invader":
                    called_off = self.click(fixture, self.control(data, "pending_retreat"))
                    self.assertEqual(called_off["battle_dialog"]["choices"], 1)
                    self.assertEqual(called_off["battle_dialog"]["phase"], "choice")

    def test_land_prompt_without_a_usable_single_button(self):
        # A mod whose single-button shell has no model, or a model without that button: the ordinary shell carries the prompt,
        # with its Auto-Resolve button and still no Begin.
        for case in ("no-shell", "no-button"):
            with self.subTest(case=case):
                fixture = "battle-land-prompt-" + case
                data = self.check_land_prompt(fixture, "pending_battle_shell", True)
                resolved = self.click(fixture, self.control(data, "auto"))
                self.assertEqual(resolved["battle_dialog"]["choices"], 1)
                called_off = self.click(fixture, self.control(data, "pending_retreat"))
                self.assertEqual(called_off["battle_dialog"]["choices"], 1)

    def test_dead_prompt_press_explains_itself(self):
        # #8802: Godot never emits `pressed` for a disabled button; the dialog listens to gui_input instead, so a click on a
        # dead Begin or Auto-Resolve button is explained on the prompt and never dispatched. Four states: normal (silent),
        # disabled (the side already voted), forced tactical (Auto-Resolve not on offer), timeout (still answerable).
        normal, _ = self.capture("battle-begin")
        self.assertEqual(normal["battle_dialog"]["prompt_notice"], "", "a working prompt stays silent")
        self.assertEqual(normal["battle_dialog"]["dead_presses"], 0)
        voted, _ = self.capture("battle-side-voted")
        for name in ("fight", "auto"):
            self.assertTrue(self.control(voted, name)["disabled"], name + " is dead once the side has voted")
        self.assertEqual(voted["battle_dialog"]["prompt_notice"], "Your side already chose Begin: the battle starts")
        self.assertEqual(voted["battle_dialog"]["dead_presses"], 0, "no press yet")
        for name in ("fight", "auto"):
            pressed = self.click("battle-side-voted", self.control(voted, name))
            dialog = pressed["battle_dialog"]
            self.assertEqual(dialog["choices"], 0, "a dead press never dispatches")
            self.assertEqual(dialog["dead_presses"], 1, "the disabled " + name + " press reached the dialog")
            self.assertEqual(dialog["pressed_refusal"], "side-already-voted-begin")
            self.assertEqual(dialog["prompt_notice"], "Your side already chose Begin: the battle starts")
            self.assertEqual(dialog["phase"], "choice")
        forced, _ = self.capture("battle-forced")
        self.assertFalse(any(row["name"] == "auto" for row in forced["battle_dialog"]["controls"]))
        self.assertFalse(self.control(forced, "fight")["disabled"])
        self.assertEqual(forced["battle_dialog"]["prompt_notice"], "Auto-Resolve is not available: this battle must be fought")
        begun = self.click("battle-forced", self.control(forced, "fight"))
        self.assertEqual(begun["battle_dialog"]["choices"], 1, "Begin still works on a forced tactical prompt")
        self.assertEqual(begun["battle_dialog"]["dead_presses"], 0)
        late, _ = self.capture("battle-timeout")
        self.assertEqual(late["battle_dialog"]["prompt_notice"], "Time ran out: the battle starts")
        self.assertFalse(self.control(late, "fight")["disabled"])
        answered = self.click("battle-timeout", self.control(late, "fight"))
        self.assertEqual(answered["battle_dialog"]["choices"], 1, "a late press still counts until the session decides")
        self.assertEqual(answered["battle_dialog"]["dead_presses"], 0)

    def test_passive_pending_prompt_has_no_buttons(self):
        # #8353: the multiplayer prompt of a fight the player is not in: the same shell and strip, no buttons, no answer.
        passive, capture = self.capture("battle-passive")
        dialog = passive["battle_dialog"]
        self.assertEqual(dialog["phase"], "choice")
        self.assertEqual(dialog["pending_shell"], "pending_battle_shell")
        names = {row["name"] for row in dialog["controls"]}
        self.assertIn("pending_title", names)
        self.assertTrue(names.isdisjoint({"fight", "fight_caption", "auto", "auto_caption", "retreat", "IDC_WITHDRAW_BUTTON"}),
                        "the passive prompt builds no choice buttons or captions")
        title = self.control(passive, "pending_title")
        self.assertTrue(title["visible"])
        self.assertTrue(title["text"].startswith("Coruscant: ") and title["text"].endswith(" 12"), title["text"])
        self.assertTrue(any(row["name"].startswith("graph_") and row["visible"] for row in dialog["controls"]),
                        "both sides' graphs are shown")
        self.assertTrue(capture.is_file())
        from tests.presentation.renderer.space_map_test_support import decode_png
        decode_png(capture.read_bytes())
        self.assertEqual(dialog["choices"], 0)

    def test_pending_strip_covers_fleet_overlay_and_uses_authored_text_anchor(self):
        prompt, _ = self.capture("battle-choice")
        title = self.control(prompt, "pending_title")
        self.assertEqual(title["text"], "Coruscant: SPACE BATTLE IMMINENT!")
        self.assertTrue(prompt["battle_dialog"]["animated_pose"])
        x, y, w, h = title["rect"]
        ax, ay = title["text_anchor"]
        factor = 0 if title["alignment"] == 0 else 1 if title["alignment"] == 2 else .5
        self.assertAlmostEqual(x + w * factor, ax, delta=.01)
        self.assertAlmostEqual(y + h / 2, ay, delta=.01)
        self.assertGreaterEqual(ay, 0, "pending title must draw inside the viewport")
        self.assertLess(ay, 100, "pending title belongs at the top of the viewport")
        for name in ("fight", "auto"):
            bx, by, bw, bh = self.control(prompt, name)["rect"]
            self.assertGreaterEqual(bx, 0)
            self.assertGreaterEqual(by, 0)
            self.assertLessEqual(bx + bw, 1280)
            self.assertLessEqual(by + bh, 720)
        land, _ = self.capture("battle-land")
        self.assertEqual(self.control(land, "pending_title")["text"], "Coruscant: PLANETARY BATTLE IMMINENT!")
        self.assertGreater(prompt["battle_dialog"]["overlay_z"], 100)
        covered = self.click("battle-choice", self.control(prompt, "fight"), overlap=True)
        self.assertEqual(covered["battle_dialog"]["phase"], "choice")

    def test_progress_lite_withdraw_observer_and_summary(self):
        full, full_capture = self.capture("battle-progress")
        self.assertTrue(full_capture.is_file())
        self.assertTrue(full["battle_dialog"]["mounted"])
        self.assertEqual(full["battle_dialog"]["phase"], "progress")
        headings = sorted((row for row in full["battle_dialog"]["controls"]
                           if row["name"] == "IDC_STATIC"), key=lambda row: row["rect"][0])
        self.assertEqual([row["text"] for row in headings], ["Rebel Alliance", "Empire"])
        self.assertAlmostEqual(full["battle_dialog"]["progress"], 1 - 2 / (10 * .6666), places=5)
        for name in ("IDC_AUTO_RESOLVE_PROGRESS_DEFENDER", "IDC_AUTO_RESOLVE_PROGRESS_INVADER"):
            self.assertAlmostEqual(self.control(full, name)["value"], full["battle_dialog"]["progress"], places=5)
        self.assertEqual(self.control(full, "IDC_DEFENDING_FORCES_LIST")["items"],
                         ["Imperial Star Destroyer", "TIE Fighter", "TIE Fighter", "TIE Bomber", "TIE Scout"])
        advanced = self.control(full, "IDC_ADVANCED_RESOLVE_INFO")
        resized = self.click("battle-progress", advanced, resize=(1440, 900))
        self.assertGreaterEqual(resized["battle_dialog"]["rebuilds"], 2)
        self.assertEqual(resized["battle_dialog"]["choices"], 0)
        for name in ("IDC_AUTO_RESOLVE_PROGRESS_DEFENDER", "IDC_AUTO_RESOLVE_PROGRESS_INVADER"):
            self.assertAlmostEqual(self.control(resized, name)["value"], full["battle_dialog"]["progress"], places=5,
                                   msg="recreated native bar failed to sample unchanged logical time")
        lite = self.click("battle-progress", advanced)
        self.assertFalse(lite["battle_dialog"]["advanced"])
        self.assertGreaterEqual(lite["battle_dialog"]["rebuilds"], 2)
        for name in ("IDC_AUTO_RESOLVE_PROGRESS_DEFENDER", "IDC_AUTO_RESOLVE_PROGRESS_INVADER"):
            self.assertAlmostEqual(self.control(lite, name)["value"], full["battle_dialog"]["progress"], places=5)
        lite_withdrawn = self.click("battle-progress", self.control(lite, "IDC_WITHDRAW_BUTTON"), before=advanced)
        self.assertFalse(lite_withdrawn["battle_dialog"]["advanced"])
        self.assertEqual(lite_withdrawn["battle_dialog"]["choices"], 1)
        self.assertTrue(self.control(lite_withdrawn, "IDC_WITHDRAW_BUTTON")["disabled"])
        withdrawn = self.click("battle-progress", self.control(full, "IDC_WITHDRAW_BUTTON"))
        self.assertEqual(withdrawn["battle_dialog"]["choices"], 1)
        self.assertTrue(self.control(withdrawn, "IDC_WITHDRAW_BUTTON")["visible"])
        self.assertTrue(self.control(withdrawn, "IDC_WITHDRAW_BUTTON")["disabled"])
        observer, _ = self.capture("battle-observer")
        self.assertFalse(self.control(observer, "IDC_WITHDRAW_BUTTON")["visible"])
        self.assertEqual(self.control(observer, "IDC_STATIC_MEDIUM")["text"], "")
        self.assertEqual(self.control(observer, "IDC_DEFENDING_FORCES_LIST")["items"], [])
        self.assertEqual(self.control(observer, "IDC_INVADING_FORCES_LIST")["items"], [])
        for row in observer["battle_dialog"]["controls"]:
            if row["name"] == "IDC_STATIC":
                self.assertEqual(row["text"], "")
        self.assertAlmostEqual(self.control(observer, "IDC_AUTO_RESOLVE_PROGRESS_DEFENDER")["value"],
                               self.control(observer, "IDC_AUTO_RESOLVE_PROGRESS_INVADER")["value"], places=5)
        summary, summary_capture = self.capture("battle-summary")
        self.assertTrue(summary_capture.is_file())
        self.assertEqual(summary["battle_dialog"]["phase"], "summary")
        self.assertEqual(summary["battle_dialog"]["loss_totals"], [2, 3])
        self.assertEqual(summary["battle_dialog"]["time"], "00:00:00")
        for name in ("IDC_SAVE_REPLAY_BUTTON", "IDC_LAND_INVADE_BUTTON", "IDC_STATIC_BOUNTY"):
            self.assertFalse(self.control(summary, name)["visible"])
        returned = self.click("battle-summary", self.control(summary, "IDC_CONTINUE_BUTTON"))
        self.assertEqual(returned["battle_dialog"]["phase"], "hidden")
        self.assertEqual(returned["battle_dialog"]["choices"], 1)

    def test_summary_count_captions_and_native_continue(self):
        summary, capture = self.capture("battle-summary")
        self.assertTrue(capture.is_file())
        # WGP-84: the row's name gadget holds the display name; the count is the icon's caption.
        self.assertEqual(self.control(summary, "IDC_YOUR_UNIT_NAME0")["text"], "TIE Fighter")
        self.assertEqual(self.control(summary, "IDC_YOUR_UNIT0")["text"], "x2")
        self.assertEqual(self.control(summary, "IDC_ENEMY_UNIT_NAME0")["text"], "X-wing")
        self.assertEqual(self.control(summary, "IDC_ENEMY_UNIT0")["text"], "x3")
        self.assertEqual(self.control(summary, "IDC_YOUR_UNIT_NAME1")["text"], "")
        self.assertEqual(summary["battle_dialog"]["summary_refreshes"], 1,
                         "unchanged rendered summary must not rewrite static captions")
        returned = self.click("battle-summary", self.control(summary, "IDC_CONTINUE_BUTTON"))
        self.assertEqual(returned["battle_dialog"]["phase"], "hidden")
        self.assertEqual(returned["battle_dialog"]["choices"], 1)
        slots, _ = self.capture("battle-summary-slots")
        self.assertEqual(self.control(slots, "IDC_YOUR_UNIT_NAME0")["text"], "Group 0")
        self.assertEqual(self.control(slots, "IDC_YOUR_UNIT0")["text"], "")
        self.assertEqual(self.control(slots, "IDC_YOUR_UNIT_NAME11")["text"], "Group 11")
        self.assertEqual(self.control(slots, "IDC_YOUR_UNIT11")["text"], "x2")
        self.assertTrue(self.control(slots, "IDC_YOUR_SCROLLBAR")["visible"])
        self.assertEqual(self.control(slots, "IDC_YOUR_HERO0")["text"], "x2")
        self.assertEqual(self.control(slots, "IDC_YOUR_HERO4")["text"], "")
        self.assertEqual(len([row for row in slots["battle_dialog"]["controls"]
                             if row["name"].startswith("IDC_YOUR_HERO")]), 5)
        self.assertEqual(slots["battle_dialog"]["loss_totals"][0], 32)
        self.assertEqual(slots["battle_dialog"]["summary_refreshes"], 1)
        scrolled = self.click("battle-summary-slots", self.control(slots, "IDC_YOUR_SCROLLBAR"), wheel=True)
        self.assertGreater(scrolled["battle_dialog"]["summary_refreshes"], 1)
        self.assertEqual(self.control(scrolled, "IDC_YOUR_UNIT_NAME0")["text"], "Group 1")
        self.assertEqual(self.control(scrolled, "IDC_YOUR_UNIT0")["text"], "x2")


if __name__ == "__main__":
    unittest.main()
