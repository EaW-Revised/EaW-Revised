"""GHUD-S01: faction shell pixels and published clock / domain states."""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticCommandBarRuntime(unittest.TestCase):
    def capture(self, seat, fixture=None, campaign="synthetic"):
        # Imported BASE/HEAD capture helpers keep their original verification policy.
        verify = isinstance(self, GalacticCommandBarRuntime)
        verify_args = ("--eawr-galactic-hud-verify", "yes") if verify else ()
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-command-bar-"))
        report, capture = directory / "report.json", directory / "capture.png"
        args = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
                "--path", str(ROOT / "apps/viewer/project"),
                *(["--render-thread", self.render_thread] if getattr(self, "render_thread", None) else []),
                "--", "--eawr-galactic", campaign,
                *verify_args, "--eawr-game-root", GAME_ROOT, "--eawr-galactic-seat", str(seat),
                "--eawr-galactic-paused", "yes", "--eawr-report", str(report),
                "--eawr-capture", str(capture)]
        if fixture:
            args += ["--eawr-galactic-hud-fixture", fixture]
        result = subprocess.run(args, cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        if verify:
            self.assertGreater(data["hud_work"]["verify_checks"], 0)
            self.assertEqual(data["hud_work"]["verify_mismatches"], 0, data["hud_work"].get("verify_detail"))
        self.assertEqual(result.returncode, 0, data.get("failure") or result.stdout + result.stderr)
        self.assertEqual(data["status"], "captured")
        self.assertTrue(data["paused"])
        # TM-05: pausing first resets fast forward to 1x, then submits the pause.
        # These are two clock commands, with no production purchase in setup (#4167).
        self.assertEqual(data["live_session"]["submitted_orders"], 2 if fixture else 1)
        if fixture:
            self.assertEqual(data["live_session"]["clock_orders"], [
                {"type": "SetSpeed", "issuer": seat, "session_tick": 0},
                {"type": "PauseGalaxy", "issuer": seat, "session_tick": 0},
            ])
        self.assertEqual(data["live_session"]["pause_depth"], 1)
        self.assertEqual(data["live_session"]["galactic_frame"], 0)
        return data, capture

    def paused_report(self, campaign, *extra):
        # Screenshot mode does not service the interactive HUD on every frame.
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-command-view-work-"))
        report = directory / "report.json"
        driver = directory / "paused.gd"
        driver.write_text('''extends SceneTree
var frame = 0
func _initialize():
    call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func _process(_delta):
    frame += 1
    if frame == 120:
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''', encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--fixed-fps", "60", "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", campaign, *extra, "--eawr-game-root", GAME_ROOT,
            "--eawr-galactic-paused", "yes", "--eawr-galactic-hud-verify", "yes",
            "--eawr-report", str(report)], cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return json.loads(report.read_text(encoding="utf-8"))

    def test_clearing_selection_releases_the_previous_income_width(self):
        """GCLW-01: the first empty readout already has its final size."""
        data = self.paused_report("synthetic", "--eawr-galactic-hud-fixture", "income-clear")
        self.assertEqual(data["map_input"]["selected"], 0)
        self.assertEqual(data["hud"]["selected_income"], "")
        work = data["hud_work"]
        self.assertGreater(work["command_updates"], 1)
        self.assertGreater(work["verify_checks"], 0)
        self.assertEqual(work["verify_mismatches"], 0, work.get("verify_detail"))

    def test_paused_selected_view_does_not_rebuild_per_render_frame(self):
        work = self.paused_report("Sandbox_Equal_Footing_Underworld")["hud_work"]
        self.assertGreaterEqual(work["updates"], 120)
        self.assertGreater(work["verify_checks"], 0)
        self.assertEqual(work["verify_mismatches"], 0, work.get("verify_detail"))
        self.assertGreater(work["command_view_rebuilds"], 0)
        # Facts/selection changes may rebuild the view; unchanged render frames may only verify it.
        self.assertLessEqual(work["command_view_rebuilds"], work["fact_rebuilds"] + 2)
        self.assertLess(work["command_view_rebuilds"], work["updates"])

    def test_each_faction_shell_and_accessible_domain(self):
        from space_map_test_support import decode_png
        pixels = []
        for seat, faction in [(1, "rebel"), (3, "empire"), (4, "underworld")]:
            with self.subTest(faction=faction):
                data, capture = self.capture(seat, "accessible")
                bar = data["command_bar"]
                self.assertEqual(bar["faction"], faction)
                self.assertGreater(bar["meshes"], 0)
                self.assertTrue(bar["ground_enabled"])
                self.assertEqual(bar["technology_visible"], faction != "underworld")
                self.assertEqual(bar["pips"], 10)
                self.assertEqual(bar["cycle"], "Day: 1")
                self.assertEqual(bar["account"], "12422")
                self.assertEqual(bar["current_pip"], 0)
                controls = {control["name"]: control for control in bar["controls"]}
                self.assertTrue(controls["b_planet_tab"]["enabled"])
                self.assertTrue(controls["b_play_pause"]["enabled"])
                # TM-03/04: fast forward is unavailable while the galaxy is paused.
                self.assertFalse(controls["b_fast_forward"]["enabled"])
                width, height, rows = decode_png(capture.read_bytes())
                # Shell qualification samples its lower-left area, away from the galaxy.
                sample = [p for row in rows[height - 130:height - 20] for p in row[:width // 3]]
                self.assertGreater(sum(max(p[:3]) > 70 for p in sample), 1000)
                pixels.append(sample)
        self.assertNotEqual(pixels[0], pixels[1])
        self.assertNotEqual(pixels[1], pixels[2])

    def test_inaccessible_selection_forces_space(self):
        data, _ = self.capture(1, "inaccessible")
        bar = data["command_bar"]
        self.assertFalse(bar["ground_enabled"])
        self.assertTrue(bar["space_tab"])
        self.assertFalse(next(c for c in bar["controls"] if c["name"] == "b_planet_tab")["enabled"])
        self.assertEqual(data["hud"]["selected_income"], "")
        # #2883: space active draws only the ground tab's art (its composite shows the space tab selected).
        self.assertEqual(self.tab_visibility(bar), {"b_space_tab": False, "b_planet_tab": True})

    @staticmethod
    def tab_visibility(bar):
        return {c["name"]: c["visible"] for c in bar["controls"] if c["name"] in ("b_space_tab", "b_planet_tab")}

    def test_ground_tab_active_draws_only_the_space_tab_art(self):
        # #2883: the selected tab is hidden so the unselected tab's composite art shows the selection once.
        data, _ = self.capture(1, "accessible")
        bar = data["command_bar"]
        self.assertFalse(bar["space_tab"])
        self.assertEqual(self.tab_visibility(bar), {"b_space_tab": True, "b_planet_tab": False})

    def test_selecting_space_tab_swaps_the_visible_tab_art(self):
        initial, _ = self.capture(1, "accessible")
        controls = {c["name"]: c for c in initial["command_bar"]["controls"]}
        # The ground tab is hidden while the ground list is active; press the visible space tab.
        point = [controls["b_space_tab"]["hit_rect"][0] + controls["b_space_tab"]["hit_rect"][2] / 2,
                 controls["b_space_tab"]["hit_rect"][1] + controls["b_space_tab"]["hit_rect"][3] / 2]
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-tab-input-"))
        report, driver = directory / "report.json", directory / "input.gd"
        driver.write_text('''extends SceneTree
var frame = 0
func _initialize():
    call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func click(down):
    var position = Vector2(''' + repr(point[0]) + ", " + repr(point[1]) + ''')
    var motion = InputEventMouseMotion.new()
    motion.position = position
    motion.global_position = position
    Input.parse_input_event(motion)
    var event = InputEventMouseButton.new()
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = down
    event.position = position
    event.global_position = position
    Input.parse_input_event(event)
func _process(_delta):
    frame += 1
    if frame == 20: click(true)
    if frame == 21: click(false)
    if frame == 60:
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''', encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "synthetic", "--eawr-galactic-seat", "1",
            "--eawr-galactic-hud-fixture", "accessible", "--eawr-galactic-hud-verify", "yes", "--eawr-game-root", GAME_ROOT,
            "--eawr-galactic-paused", "yes", "--eawr-report", str(report)],
            cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertGreater(data["hud_work"]["verify_checks"], 0)
        self.assertEqual(data["hud_work"]["verify_mismatches"], 0, data["hud_work"].get("verify_detail"))
        self.assertEqual(result.returncode, 0, data.get("failure") or result.stdout + result.stderr)
        bar = data["command_bar"]
        self.assertTrue(bar["space_tab"])
        self.assertTrue(bar["ground_enabled"])
        self.assertEqual(self.tab_visibility(bar), {"b_space_tab": False, "b_planet_tab": True})
        planet = next(c for c in bar["controls"] if c["name"] == "b_planet_tab")
        self.assertTrue(planet["enabled"])

    def test_state_art_keeps_its_own_size_whatever_the_icon_and_blank_are(self):
        """GCF-02: a layer with the stock bar in which the lit pause button's art is larger than its blank and icon (which stay
        alike), and the fast-forward button has a 2 x 2 blank and no icon."""
        import xml.etree.ElementTree as ET
        from tools.inventory.corpus import Corpus
        from tools.inventory.mtd_inventory import parse_mtd
        corpus = Corpus(GAME_ROOT)
        sizes = {entry.name.lower(): (entry.width, entry.height) for entry in parse_mtd(
            corpus.read_effective("foc", "Data/Art/Textures/mt_commandbar.mtd").data)}
        lit, small = "i_button_flash.tga", "i_dialogue_frame_small_top_left.tga"
        tree = ET.fromstring(corpus.read_effective("foc", "Data/XML/CommandBarComponents.xml").data)
        components = {node.get("Name"): node for node in tree}
        pause, fast = components["b_play_pause"], components["b_fast_forward"]
        blank = pause.findtext("Blank_Texture_Name").strip().lower()
        self.assertEqual(blank, pause.findtext("Icon_Texture_Name").strip().lower())
        self.assertNotEqual(sizes[lit], sizes[blank])
        pause.find("Selected_Texture_Name").text = lit
        fast.find("Blank_Texture_Name").text = small
        fast.remove(fast.find("Icon_Texture_Name"))
        dark = fast.findtext("Disabled_Texture_Name").strip().lower()
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-state-art-"))
        target = directory / "mod/Data/XML/CommandBarComponents.xml"
        target.parent.mkdir(parents=True)
        target.write_bytes(ET.tostring(tree, encoding="utf-8"))
        report = directory / "report.json"
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(ROOT / "apps/viewer/project"), "--", "--eawr-galactic", "synthetic",
            "--eawr-galactic-seat", "1", "--eawr-game-root", GAME_ROOT, "--eawr-mod-root", str(directory / "mod"),
            "--eawr-galactic-paused", "yes", "--eawr-galactic-hud-fixture", "accessible", "--eawr-report", str(report),
            "--eawr-capture", str(directory / "capture.png")],
            cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        controls = {row["name"]: row for row in json.loads(report.read_text(encoding="utf-8"))["command_bar"]["controls"]}
        scale = controls["b_play_pause"]["rect"][2] / sizes[blank][0]
        for name, state, layer, texture in (("b_play_pause", "selected", "state_rect", lit),
                                            ("b_play_pause", "selected", "flash_rect", lit),
                                            ("b_fast_forward", "disabled", "state_rect", dark)):
            with self.subTest(button=name, layer=layer):
                row = controls[name]
                self.assertEqual(row["state"], state, row)
                x, y, width, height = row[layer]
                bx, by, bw, bh = row["rect"]
                for now, wanted in ((width, sizes[texture][0] * scale), (height, sizes[texture][1] * scale),
                                    (x + width / 2, bx + bw / 2), (y + height / 2, by + bh / 2)):
                    self.assertAlmostEqual(now, wanted, delta=0.1, msg=row)

    def test_flash_with_its_own_picture_ignores_the_button_scale(self):
        """#13029: a layer with the stock bar in which the pause button has Scale 0.7 and a flash picture of its own."""
        import xml.etree.ElementTree as ET
        from tools.inventory.corpus import Corpus
        from tools.inventory.mtd_inventory import parse_mtd
        corpus = Corpus(GAME_ROOT)
        sizes = {entry.name.lower(): (entry.width, entry.height) for entry in parse_mtd(
            corpus.read_effective("foc", "Data/Art/Textures/mt_commandbar.mtd").data)}
        flash, factor = "i_button_flash.tga", 0.7
        tree = ET.fromstring(corpus.read_effective("foc", "Data/XML/CommandBarComponents.xml").data)
        pause = next(node for node in tree if node.get("Name") == "b_play_pause")
        blank = pause.findtext("Blank_Texture_Name").strip().lower()
        self.assertNotEqual(sizes[flash], sizes[blank])
        for tag, value in (("Flash_Texture_Name", flash), ("Scale", str(factor))):
            for old in pause.findall(tag):
                pause.remove(old)
            ET.SubElement(pause, tag).text = value
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-own-flash-"))
        target = directory / "mod/Data/XML/CommandBarComponents.xml"
        target.parent.mkdir(parents=True)
        target.write_bytes(ET.tostring(tree, encoding="utf-8"))
        report = directory / "report.json"
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(ROOT / "apps/viewer/project"), "--", "--eawr-galactic", "synthetic",
            "--eawr-galactic-seat", "1", "--eawr-game-root", GAME_ROOT, "--eawr-mod-root", str(directory / "mod"),
            "--eawr-galactic-paused", "yes", "--eawr-galactic-hud-fixture", "accessible", "--eawr-report", str(report),
            "--eawr-capture", str(directory / "capture.png")],
            cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        row = next(control for control in json.loads(report.read_text(encoding="utf-8"))["command_bar"]["controls"]
                   if control["name"] == "b_play_pause")
        x, y, width, height = row["flash_rect"]
        bx, by, bw, bh = row["rect"]
        shell = bw / (sizes[blank][0] * factor)
        for now, wanted in ((width, sizes[flash][0] * shell), (height, sizes[flash][1] * shell),
                            (x + width / 2, bx + bw / 2), (y + height / 2, by + bh / 2)):
            self.assertAlmostEqual(now, wanted, delta=0.1, msg=row)

    def test_multiplayer_preview_disables_clock_controls(self):
        data, _ = self.capture(1)
        self.assertEqual(data["command_bar"]["cycle"], "")
        self.assertIsNone(data["command_bar"]["current_pip"])
        controls = {control["name"]: control for control in data["command_bar"]["controls"]}
        self.assertFalse(controls["b_play_pause"]["enabled"])
        self.assertFalse(controls["b_fast_forward"]["enabled"])

    def test_campaign_fiscal_provider_publishes_sourced_date_and_pip(self):
        data, _ = self.capture(1, campaign="Sandbox_Equal_Footing_Underworld")
        clock, bar = data["live_session"], data["command_bar"]
        self.assertGreater(clock["fiscal_end"], clock["fiscal_start"])
        # WGEP-59: live campaign setup initializes the first fiscal window.
        self.assertEqual(clock["fiscal_cycle"], 1)
        self.assertEqual(bar["cycle"], "Day: 1")
        self.assertEqual(bar["current_pip"], 0)

    def test_mouse_clock_presses_each_submit_one_command(self):
        # #10286: the clock presses are made by mouse and each one is one command. Since #7973 a press acts on what the pause
        # button shows (the request in flight), so a second press in the same frame would reverse the first; the steps below
        # wait on wall time for the session's answer. The Space key is not pressed here: without saved settings it starts the
        # cinematic tour instead of pausing.
        initial, _ = self.capture(1, "accessible")
        hit_points = {control["name"]: [control["hit_rect"][0] + control["hit_rect"][2] / 2,
            control["hit_rect"][1] + control["hit_rect"][3] / 2]
            for control in initial["command_bar"]["controls"]}
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-command-input-"))
        report = directory / "report.json"
        driver = directory / "input.gd"
        driver.write_text('''extends SceneTree
var frame = 0
var resumed_at = 0
var forwarded_at = 0
var forward_released = false
var paused_at = 0
var pause_released = false
var hit_points = JSON.parse_string(''' + repr(json.dumps(hit_points)) + ''')
func _initialize():
    call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
    for name in ["b_space_tab", "b_planet_tab", "b_play_pause", "b_fast_forward"]:
        var target = root.find_child(name, true, false)
        target.pressed.connect(func(): print("HUD_PRESS ", name))
func click(name, down):
    var target = root.find_child(name, true, false)
    assert(target != null)
    var point = hit_points[name]
    var position = Vector2(point[0], point[1])
    var motion = InputEventMouseMotion.new()
    motion.position = position
    motion.global_position = position
    Input.parse_input_event(motion)
    var event = InputEventMouseButton.new()
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = down
    event.position = position
    event.global_position = position
    Input.parse_input_event(event)
func _process(_delta):
    frame += 1
    var now = Time.get_ticks_msec()
    if frame == 20: click("b_space_tab", true)
    if frame == 21: click("b_space_tab", false)
    if frame == 25: click("b_planet_tab", true)
    if frame == 26: click("b_planet_tab", false)
    # The session answers a press some ticks later; every step after the first waits for wall time, not frames.
    if frame == 30: click("b_play_pause", true)
    if frame == 31:
        click("b_play_pause", false)
        resumed_at = now
    if resumed_at > 0 and forwarded_at == 0 and now - resumed_at > 2500:
        click("b_fast_forward", true)
        forwarded_at = now
    if forwarded_at > 0 and not forward_released and now - forwarded_at > 100:
        click("b_fast_forward", false)
        forward_released = true
    if forward_released and paused_at == 0 and now - forwarded_at > 2500:
        click("b_play_pause", true)
        paused_at = now
    if paused_at > 0 and not pause_released and now - paused_at > 100:
        click("b_play_pause", false)
        pause_released = true
    if paused_at > 0 and now - paused_at > 4000:
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''', encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "synthetic", "--eawr-galactic-seat", "1",
            "--eawr-galactic-hud-fixture", "accessible", "--eawr-galactic-hud-verify", "yes", "--eawr-game-root", GAME_ROOT,
            "--eawr-galactic-paused", "yes", "--eawr-report", str(report)],
            cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertGreater(data["hud_work"]["verify_checks"], 0)
        self.assertEqual(data["hud_work"]["verify_mismatches"], 0, data["hud_work"].get("verify_detail"))
        self.assertEqual(result.returncode, 0, data.get("failure") or result.stdout + result.stderr)
        for name in ["b_space_tab", "b_planet_tab", "b_play_pause", "b_fast_forward"]:
            self.assertIn("HUD_PRESS " + name, result.stdout + result.stderr)
        # Setup pause: 1x and pause (2). Then resume (3), fast forward (4), and the pause: 1x (5) and pause (6) (TM-05).
        self.assertEqual(data["live_session"]["submitted_orders"], 6)
        self.assertEqual(data["live_session"]["pause_depth"], 1)
        self.assertEqual(data["live_session"]["strategic_speed_raw"], 1 << 24)
        self.assertFalse(data["command_bar"]["space_tab"])
        self.assertEqual(data["map_input"]["selected"], initial["map_input"]["selected"])
        self.assertEqual(data["map_input"]["selection_invalidations"], 0)


    def live_tick_rate(self, hit_points, fast, ai):
        """#4031: run the live galaxy unpaused for a few seconds (F3 overlay on) and return the report."""
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-tick-rate-"))
        report, driver = directory / "report.json", directory / "rate.gd"
        point = hit_points["b_fast_forward"]
        driver.write_text('''extends SceneTree
var frame = 0
var started = 0
func _initialize():
    call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func click(down):
    var position = Vector2(''' + repr(point[0]) + ", " + repr(point[1]) + ''')
    var motion = InputEventMouseMotion.new()
    motion.position = position
    motion.global_position = position
    Input.parse_input_event(motion)
    var event = InputEventMouseButton.new()
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = down
    event.position = position
    event.global_position = position
    Input.parse_input_event(event)
func f3():
    for down in [true, false]:
        var event = InputEventKey.new()
        event.keycode = KEY_F3
        event.pressed = down
        Input.parse_input_event(event)
func _process(_delta):
    frame += 1
    if frame == 10: f3()
    if frame == 30 and ''' + ("true" if fast else "false") + ''': click(true)
    if frame == 31 and ''' + ("true" if fast else "false") + ''': click(false)
    if frame == 31: started = Time.get_ticks_msec()
    if started > 0 and Time.get_ticks_msec() - started > 5000:
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''', encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "Sandbox_Equal_Footing_Underworld", "--eawr-galactic-seat", "1",
            "--eawr-galactic-ai", "on" if ai else "off", "--eawr-galactic-hud-verify", "yes", "--eawr-game-root", GAME_ROOT,
            "--eawr-report", str(report)], cwd=ROOT, capture_output=True, text=True, timeout=600, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertGreater(data["hud_work"]["verify_checks"], 0)
        self.assertEqual(data["hud_work"]["verify_mismatches"], 0, data["hud_work"].get("verify_detail"))
        self.assertEqual(result.returncode, 0, data.get("failure") or result.stdout + result.stderr)
        return data

    def test_fast_forward_applies_its_factor_to_the_tick_rate(self):
        # #4031: the applied factor in a real live run, observed through the F3 overlay's TICKS/S.
        initial, _ = self.capture(1, campaign="Sandbox_Equal_Footing_Underworld")
        controls = {control["name"]: control for control in initial["command_bar"]["controls"]}
        # The capture is paused, where the button is disabled; only its place is used here.
        hit_points = {name: [control["hit_rect"][0] + control["hit_rect"][2] / 2,
            control["hit_rect"][1] + control["hit_rect"][3] / 2] for name, control in controls.items()}
        for ai in (False, True):
            with self.subTest(ai=ai):
                normal = self.live_tick_rate(hit_points, False, ai)["perf_overlay"]
                fast_report = self.live_tick_rate(hit_points, True, ai)
                fast = fast_report["perf_overlay"]
                self.assertTrue(normal["shown"] and fast["shown"])
                self.assertEqual(normal["tick_source"], "live_session")
                self.assertEqual(normal["clock"]["speed_factor"], 1.0)
                self.assertEqual(fast["clock"]["speed_factor"], 4.0)
                self.assertEqual(fast_report["live_session"]["strategic_speed_raw"], 4 * (1 << 24))
                print("tick rate ai=%s: 1x %.1f/s (tick %.2f ms), fast forward %.1f/s (tick %.2f ms)" % (
                    ai, normal["ticks_per_second"], normal["tick_ms_avg"], fast["ticks_per_second"], fast["tick_ms_avg"]))
                # Observation: the rates above are numbers for the PR, not a gate (loaded hosts). The gate is the
                # injected-clock schedule test in galactic_live_game_session_tests.
                self.assertGreater(fast["ticks"], 0)


if __name__ == "__main__":
    unittest.main()
