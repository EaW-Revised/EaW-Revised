"""GBT-01 to GBT-03, GBT-13, GBT-15, GBT-16, GBT-27: the galactic build tray in the galaxy view (docs/ui/galactic-build-tray.md).

A stock Empire sandbox staged at tech 5 with a level 5 star base offers more space choices than the bar has slots, so
the handle reads +N; the stock start fits the bar, and its handle is there all the same, with no count, and the tray
and Tab open on it (owner, 2026-11-19). A tray entry buys through the bar's own path. With the Tweaks switch off
nothing is built and nothing about the tray is reported, even with a broken grouping file. The cases above run the
add-on tray; the replacing tray (the shipped default) has its own cases at the end.
"""
import json
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET

from tests.presentation.renderer import planet_finder_layer
from tests.presentation.renderer import test_viewer_galactic_command_bar_runtime as support

ROOT, RUNTIME, GAME_ROOT = support.ROOT, support.RUNTIME, support.GAME_ROOT
CAMPAIGN = "Sandbox_Equal_Footing_Empire"
sys.path.insert(0, str(ROOT / "tests/assets/fixtures"))
import scene_fixture  # noqa: E402

# #12970: more shell meshes behind the bar's slots than the engine keeps in order without a draw index (16 siblings). The top one
# has the first colour, all below it the second.
SHELL_LAYERS = 20
TOP_COLOUR, COVERED_COLOUR = (0, 255, 0), (255, 0, 255)


def shell_with_layers(model, rect):
    """The bytes of a command bar shell with SHELL_LAYERS more meshes on its root bone, each a quad over `rect` (left, bottom,
    right, top in shell units), one above the other."""
    fixture = scene_fixture
    left, bottom, right, top = rect
    chunks, offset = [], 0
    while offset + 8 <= len(model):
        kind, word = struct.unpack_from("<II", model, offset)
        end = offset + 8 + (word & 0x7FFFFFFF)
        chunks.append((kind, model[offset:end]))
        offset = end
    joints = next(index for index, (kind, _) in enumerate(chunks) if kind == 0x600)
    first = sum(kind in (0x400, 0x1300) for kind, _ in chunks[:joints])
    layers, bindings = b"", b""
    for layer in range(SHELL_LAYERS):
        height = 10000.0 + layer  # above every mesh of the bar: the shell is drawn in the order of its heights
        texture = "eawr_layer_top.tga" if layer == SHELL_LAYERS - 1 else "eawr_layer_covered.tga"
        parameters = fixture._chunk(0x10101, fixture._cstring("MeshAlpha.fx")) + fixture._chunk(
            0x10105, fixture._mini(1, fixture._cstring("BaseTexture")) + fixture._mini(2, fixture._cstring(texture)))
        corners = ((left, bottom, 0, 1), (right, bottom, 1, 1), (right, top, 1, 0), (left, top, 0, 0))
        geometry = (fixture._chunk(0x10001, struct.pack("<II", 4, 2)) + fixture._chunk(0x10002, fixture._cstring("alD3dVertNU2"))
                    + fixture._chunk(0x10007, b"".join(fixture._vertex((x, y, height), (0, 0, 1), (u, v)) for x, y, u, v in corners))
                    + fixture._chunk(0x10004, struct.pack("<6H", 0, 1, 2, 0, 2, 3)))
        info = struct.pack("<I3f3fIII", 1, left, bottom, height, right, top, height, 0, 0, 0)
        layers += fixture._chunk(0x400, fixture._chunk(0x401, fixture._cstring(f"eawr_layer_{layer}")) + fixture._chunk(0x402, info)
                                 + fixture._chunk(0x10100, parameters, True) + fixture._chunk(0x10000, geometry, True), True)
        bindings += fixture._chunk(0x602, fixture._mini(2, struct.pack("<I", first + layer)) + fixture._mini(3, struct.pack("<I", 0)))
    # The connections: a header with the number of bound objects (field 1), the objects, then the proxies.
    body = chunks[joints][1][8:]
    header_end = 8 + (struct.unpack_from("<I", body, 4)[0] & 0x7FFFFFFF)
    header, at = bytearray(body[:header_end]), 8
    while header[at] != 1:
        at += 2 + header[at + 1]
    bound = struct.unpack_from("<I", header, at + 2)[0]
    struct.pack_into("<I", header, at + 2, bound + SHELL_LAYERS)
    objects_end = header_end
    for _ in range(bound):
        objects_end += 8 + (struct.unpack_from("<I", body, objects_end + 4)[0] & 0x7FFFFFFF)
    connections = fixture._chunk(0x600, bytes(header) + body[header_end:objects_end] + bindings + body[objects_end:], True)
    return (b"".join(data for _, data in chunks[:joints]) + layers + connections
            + b"".join(data for _, data in chunks[joints + 1:]))

DRIVER = '''extends SceneTree
var frame = 0
var elapsed = 0.0
var seen = -1
var opened = -1
var done = false
var space = JSON.parse_string(%(space)s)
var open_tray = %(open)s
var press_handle = %(press)s
var clicks = JSON.parse_string(%(clicks)s)
var probe = %(probe)s
var probe_at = -1
var probe_log = {}
var probe_target = null
var probe_close_at = -1
var probe_pos = Vector2()
var plan_mode = %(plan)s
var plan = []
var plan_index = -1
var plan_done = 0
var capture_path = %(capture)s
func _initialize(): call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func press(position, button = MOUSE_BUTTON_LEFT):
    var motion = InputEventMouseMotion.new()
    motion.position = position
    motion.global_position = position
    Input.parse_input_event(motion)
    for down in [true, false]:
        var event = InputEventMouseButton.new()
        event.button_index = button
        event.pressed = down
        event.position = position
        event.global_position = position
        Input.parse_input_event(event)
var states = []
var held = null
var hold_at = Vector2()
var hold_frame = 0
var hold_overflow = false
var hold_log = {}
func hold_queue(action):
    hold_overflow = action["overflow"]
    held = root.find_child("build_tray_queue_space_6" if hold_overflow else "build_tray_queue_space_0", true, false)
    hold_at = held.get_global_rect().get_center()
    hover(hold_at)
    # A rapid first click removes the tail, but its order has not yet been published when the next press lands.
    if hold_overflow:
        send_item(["button", hold_at, MOUSE_BUTTON_RIGHT, true, false])
        send_item(["button", hold_at, MOUSE_BUTTON_RIGHT, false, false])
        Input.flush_buffered_events()
    send_item(["button", hold_at, MOUSE_BUTTON_RIGHT, true, false])
    Input.flush_buffered_events()
    hold_log = {"pressed": held.button_pressed, "released": false}
    held.pressed.connect(func(): hold_log["released"] = true)
    states.append(hold_log)
    hold_frame = frame
    if not hold_overflow: key("Space", false)
func service_hold():
    # Let the second slot disappear on completion, or let the earlier cancel reach the paused strip.
    if frame - hold_frame < 20: return
    if not hold_overflow and shown("build_tray_queue_space_1"):
        if frame - hold_frame > 2400: finish()
        return
    hold_log["still_down"] = held.button_pressed and held.is_visible_in_tree()
    send_item(["button", hold_at, MOUSE_BUTTON_RIGHT, false, false])
    Input.flush_buffered_events()
    held = null
    if not hold_overflow: key("Space", false)
    opened = frame - 20 * clicks.size()

func key(name, ctrl):
    for down in [true, false]:
        var event = InputEventKey.new()
        event.keycode = OS.find_keycode_from_string(name)
        # A bare key also carries its physical code (the tray key reads it); a Ctrl chord is sent as the planet
        # search's own tests send it, the key code alone.
        if not ctrl: event.physical_keycode = event.keycode
        event.ctrl_pressed = ctrl
        event.pressed = down
        Input.parse_input_event(event)
func hover(position):
    var motion = InputEventMouseMotion.new()
    motion.position = position
    motion.global_position = position
    Input.parse_input_event(motion)
func behind_buttons():
    # Hud buttons of another shell (the planet menu) whose centre lies under the open tray panel.
    var panel = root.find_child("GalacticBuildTray", true, false)
    var found = []
    if panel == null or not panel.is_visible_in_tree(): return found
    var bar = panel.get_parent()
    var area = panel.get_global_rect()
    for node in root.find_children("*", "EawrHudButton", true, false):
        var host = node.get_parent()
        if host == bar or host == null or host.get_class() != "EawrTacticalHud" or not node.is_visible_in_tree(): continue
        if area.has_point(node.get_global_rect().get_center()): found.append(node)
    return found
func tray_targets():
    # A tray card, a category header and an empty point of the panel (nothing of the tray drawn there).
    var panel = root.find_child("GalacticBuildTray", true, false)
    var found = {}
    if panel == null or not panel.is_visible_in_tree(): return found
    var rects = []
    probe_log["children"] = []
    for node in panel.get_parent().get_children():
        probe_log["children"].append([node.get_class(), str(node.name), node.visible if node is CanvasItem else null, str(node.get_global_rect().size) if node is Control else ""])
        if node == panel or not (node is Control) or not node.visible: continue
        var rect = node.get_global_rect()
        # A header label's rect has no height of its own (its text is drawn from its top edge): click on that edge.
        if node.get_class() == "EawrHudText" and rect.size.x > 0:
            if not found.has("header"): found["header"] = rect.position + Vector2(rect.size.x * 0.5, 3)
            continue
        if rect.size.x <= 0 or rect.size.y <= 0: continue
        rects.append(rect)
        if node.get_class() == "EawrHudButton" and not node.name.begins_with("GalacticBuildTray") and not found.has("card"): found["card"] = rect.get_center()
    var area = panel.get_global_rect()
    var y = area.position.y + 6
    while y < area.end.y - 6 and not found.has("background"):
        var x = area.position.x + 6
        while x < area.end.x - 6:
            var point = Vector2(x, y)
            var covered = false
            for rect in rects:
                if rect.has_point(point):
                    covered = true
                    break
            if not covered:
                found["background"] = point
                break
            x += 6
        y += 6
    return found
func build_plan():
    var targets = tray_targets()
    probe_log["targets"] = {}
    for name in targets: probe_log["targets"][name] = [targets[name].x, targets[name].y]
    for name in targets:
        var p = targets[name]
        plan.append(["hover", p])
        for button in [MOUSE_BUTTON_LEFT, MOUSE_BUTTON_RIGHT, MOUSE_BUTTON_MIDDLE]:
            plan.append(["button", p, button, true, false])
            plan.append(["button", p, button, false, false])
            plan.append(["button", p, button, true, true])
            plan.append(["button", p, button, false, false])
            plan.append(["button", p, button, true, false])
            for step in range(1, 5): plan.append(["motion", p + Vector2(-60 * step, 10 * step), button])
            plan.append(["button", p + Vector2(-240, 40), button, false, false])
        for wheel in [MOUSE_BUTTON_WHEEL_UP, MOUSE_BUTTON_WHEEL_DOWN]:
            plan.append(["button", p, wheel, true, false])
            plan.append(["button", p, wheel, false, false])
    probe_log["events"] = plan.size()
func send_item(item):
    var kind = item[0]
    var p = item[1]
    if kind == "hover":
        hover(p)
        return
    if kind == "motion":
        var motion = InputEventMouseMotion.new()
        motion.position = p
        motion.global_position = p
        motion.button_mask = 1 << (item[2] - 1)
        Input.parse_input_event(motion)
        return
    var event = InputEventMouseButton.new()
    event.position = p
    event.global_position = p
    event.button_index = item[2]
    event.pressed = item[3]
    event.double_click = item[4]
    event.button_mask = (1 << (item[2] - 1)) if (item[3] and item[2] <= 3) else 0
    Input.parse_input_event(event)
func hovered_info():
    var control = root.gui_get_hovered_control()
    if control == null: return {"path": "", "z": -1, "in_layer": false}
    var panel = root.find_child("GalacticBuildTray", true, false)
    return {"path": str(control.get_path()), "z": control.z_index, "in_layer": panel != null and control.get_parent() == panel.get_parent()}
func shown(name):
    var node = root.find_child(name, true, false)
    return node != null and node.is_visible_in_tree()
func finish():
    done = true
    if probe or plan_mode: states.append({"probe": probe_log})
    var file = FileAccess.open(capture_path.get_basename() + "-steps.json", FileAccess.WRITE)
    file.store_string(JSON.stringify(states))
    file.close()
    root.get_texture().get_image().save_png(capture_path)
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
func _process(delta):
    elapsed += delta
    if done or elapsed < 1.0: return false
    frame += 1
    # The space tab's hit area (from a first run's report) is smaller than its art: press its centre.
    if frame == 40 and space != null: press(Vector2(space[0], space[1]))
    if frame < 80: return false
    if held != null:
        service_hold()
        return false
    if not open_tray:
        if frame == 100: finish()
        return false
    var handle = root.find_child("GalacticBuildTrayHandle", true, false)
    if seen < 0 and handle != null and handle.is_visible_in_tree(): seen = frame
    if seen > 0 and opened < 0 and frame == seen + 20:
        if press_handle: press(handle.get_global_rect().get_center())
        opened = frame
    if plan_mode and opened > 0:
        if plan_index < 0 and frame == opened + 30:
            build_plan()
            plan_index = 0
        elif plan_index >= 0:
            if plan_index < plan.size():
                send_item(plan[plan_index])
                plan_index += 1
            else:
                plan_done += 1
                if plan_done == 10: finish()
        return false
    if probe and opened > 0:
        # The pointer over a planet-menu button behind the open tray: the tray must hold the hover and the tooltip.
        var behind = behind_buttons()
        if probe_at < 0 and frame == opened + 30:
            probe_log["behind"] = behind.size()
            if behind.is_empty(): finish()
            else:
                probe_target = behind[0]
                probe_log["target"] = str(probe_target.get_path())
                probe_pos = probe_target.get_global_rect().get_center()
                hover(probe_pos)
                probe_at = frame
        elif probe_at > 0 and frame == probe_at + 30:
            probe_log["hovered"] = hovered_info()
            probe_log["target_hovered"] = probe_target.is_hovered()
            # Close the tray from its handle: the planet view gets the pointer back.
            press(handle.get_global_rect().get_center())
            probe_close_at = frame
            probe_at = -2
        elif probe_close_at > 0 and frame == probe_close_at + 20:
            hover(probe_pos)
        elif probe_close_at > 0 and frame == probe_close_at + 50:
            probe_log["closed_hovered"] = hovered_info()
            finish()
        return false
    if opened > 0:
        var step = (frame - opened) / 20
        if (frame - opened) %% 20 == 0 and step >= 1 and step <= clicks.size():
            # A step is a click [x, y], a right click {"right": [x, y]}, a key {"key": name, "ctrl": bool} or a pointer
            # move {"move": [x, y]}.
            var at = clicks[step - 1]
            if at is Dictionary and at.has("move"): hover(Vector2(at["move"][0], at["move"][1]))
            elif at is Dictionary and at.has("right"): press(Vector2(at["right"][0], at["right"][1]), MOUSE_BUTTON_RIGHT)
            elif at is Dictionary and at.has("hold_queue"): hold_queue(at)
            elif at is Dictionary: key(at["key"], at.get("ctrl", false))
            else: press(Vector2(at[0], at[1]))
        if (frame - opened) %% 20 == 15 and step >= 1 and step <= clicks.size():
            var state = {"handle": shown("GalacticBuildTrayHandle"), "panel": shown("GalacticBuildTray")}
            # A pointer move also records whether the control under it swaps its picture for a hover one.
            var done_step = clicks[step - 1]
            if done_step is Dictionary and done_step.has("move"):
                var over = root.gui_get_hovered_control()
                state["swaps_pad"] = over is TextureButton and over.texture_hover != null
            states.append(state)
        if frame - opened >= 20 * (clicks.size() + 1) + 20: finish()
    if frame > 900 and hold_log.is_empty(): finish()
    return false
'''


def centre(rect):
    return [rect[0] + rect[2] / 2, rect[1] + rect[3] / 2]


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires the GPU viewer and installed FoC")
class GalacticBuildTrayRuntime(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        from tools.inventory.corpus import Corpus

        cls.directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-build-tray-"))
        # The Revised layer with the shipped tray files (GBT-11, GBT-12), mounted through the settings file.
        cls.layer = cls.directory / "revised"
        layer_xml = cls.layer / "Data/XML"
        layer_xml.mkdir(parents=True)
        for name in ("RevisedBuildTray.xml", "RevisedBuildTrayGroups.xml"):
            shutil.copyfile(ROOT / "tools/revised_build_tray" / name, layer_xml / name)
        # The planet search (opened with Ctrl+F in the open-state case) builds its dialog from its own layer file.
        shutil.copyfile(ROOT / "tools/revised_planet_search/RevisedPlanetSearch.xml", layer_xml / "RevisedPlanetSearch.xml")
        planet_finder_layer.install_art(cls.layer)
        # A broken copy of the layer: the grouping file does not parse.
        cls.broken_layer = cls.directory / "revised-broken"
        shutil.copytree(cls.layer, cls.broken_layer)
        (cls.broken_layer / "Data/XML/RevisedBuildTrayGroups.xml").write_text("<Not_The_Tray_Groups/>", encoding="utf-8")
        # The overflowing start: tech 5, a level 5 star base at Coruscant and credits for every choice.
        cls.mod = cls.directory / "mod"
        xml = cls.mod / "Data/XML"
        xml.mkdir(parents=True)
        source = Corpus(pathlib.Path(GAME_ROOT)).read_effective("foc", "data/xml/campaigns_underworld_gc.xml")
        tree = ET.fromstring(source.data)
        campaign = next(node for node in tree if node.get("Name") == CAMPAIGN)
        for node in campaign:
            text = (node.text or "").strip()
            if node.tag == "Starting_Tech_Level" and text.startswith("Empire,"):
                node.text = "Empire, 5"
            elif node.tag == "Starting_Credits" and text.startswith("Empire,"):
                node.text = "Empire, 50000"
            elif node.tag == "Starting_Forces":
                fields = [value.strip() for value in text.split(",")]
                if len(fields) == 3 and fields[:2] == ["Empire", "Coruscant"] and "Star_Base" in fields[2]:
                    node.text = "Empire, Coruscant, Empire_Star_Base_5"
        (xml / "campaigns_underworld_gc.xml").write_bytes(ET.tostring(tree, encoding="utf-8"))
        # Since the bar binds every numbered slot (GHUD-S91, 26 in stock FoC), Coruscant's choices fit the bar; the mod
        # authors the slot limit (GHUD-S92) at 16, 8 per row, so the space list overflows and the tray has work to do.
        constants = ET.fromstring(Corpus(pathlib.Path(GAME_ROOT)).read_effective("foc", "data/xml/gameconstants.xml").data)
        for old in constants.findall("Strategic_Command_Bar_Buildable_Row_Count"):
            constants.remove(old)
        ET.SubElement(constants, "Strategic_Command_Bar_Buildable_Row_Count").text = "16"
        (xml / "GameConstants.xml").write_bytes(ET.tostring(constants, encoding="utf-8"))
        # GBT-21: a copy that lets a human queue hold 15 entries, so the queue strip has a "+N" slot to show.
        cls.queue_mod = cls.directory / "mod-queue"
        shutil.copytree(cls.mod, cls.queue_mod)
        ET.SubElement(constants, "Max_Build_Queue").text = "15"
        (cls.queue_mod / "Data/XML/GameConstants.xml").write_bytes(ET.tostring(constants, encoding="utf-8"))
        # GBT-14: a copy whose Coruscant also has the stock ground factories, so the GROUND tab overflows too.
        cls.ground_mod = cls.directory / "mod-ground"
        shutil.copytree(cls.mod, cls.ground_mod)
        for name in ("E_Ground_Barracks", "E_Ground_Light_Vehicle_Factory", "E_Ground_Heavy_Vehicle_Factory",
                     "E_Ground_Advanced_Vehicle_Factory", "E_Ground_Officer_Academy"):
            forces = ET.SubElement(campaign, "Starting_Forces")
            forces.text = "Empire, Coruscant, " + name
        (cls.ground_mod / "Data/XML/campaigns_underworld_gc.xml").write_bytes(ET.tostring(tree, encoding="utf-8"))

    def tab_point(self, name):
        """The centre of a production tab's hit area, read once from a run on the overflowing start."""
        cls = type(self)
        if getattr(cls, "_tab_points", None) is None:
            initial, _ = self.run_viewer("initial", overflow=True, space=False)
            cls._tab_points = {control["name"]: centre(control["hit_rect"])
                               for control in initial["command_bar"]["controls"] if control["name"].endswith("_tab")}
        return cls._tab_points[name]

    def space_point(self):
        return self.tab_point("b_space_tab")

    def run_viewer(self, name, *, overflow, space, open_tray=False, clicks=(), switch=None, layer=None, tray_key=None,
                   mod=None, size="1280x720", probe=False, extra=(), plan=False, press_handle=True, default=False,
                   campaign=CAMPAIGN):
        settings = self.directory / (name + ".cfg")
        lines = ["eawr-settings 1", "revised_layer_enabled=1", "revised_layer_path=" + (layer or self.layer).as_posix()]
        # The add-on tray unless a case asks for the layer's own default (the replacing tray) or switches it off.
        if switch is not None or not default:
            lines.append("gameplay.galactic_build_tray=" + ("0" if switch is False else "1"))
            lines.append("migrate.build_tray_choices=1")
        if any(isinstance(step, dict) and "hold_queue" in step for step in clicks):
            lines.append("gameplay.space_pauses_galactic=1")
        if tray_key is not None:
            lines.append("key.GALACTIC_BUILD_TRAY=" + tray_key)
        settings.write_text("\n".join(lines) + "\n", encoding="utf-8")
        report, capture, driver = (self.directory / (name + suffix) for suffix in (".json", ".png", ".gd"))
        driver.write_text(DRIVER % {
            "space": repr(json.dumps(self.space_point() if space else None)), "open": "true" if open_tray else "false",
            "clicks": repr(json.dumps([step if isinstance(step, dict) else list(step) for step in clicks])),
            "capture": json.dumps(capture.as_posix()), "probe": "true" if probe else "false", "plan": "true" if plan else "false",
            "press": "true" if press_handle else "false"},
            encoding="utf-8")
        arguments = ["--eawr-galactic", campaign, "--eawr-game-root", GAME_ROOT, "--eawr-galactic-paused", "yes",
                     "--eawr-galactic-dismiss-story", "yes", "--eawr-settings-file", str(settings), "--eawr-report", str(report),
                     "--eawr-environment", "map", "--eawr-lighting", "sh", "--eawr-shadows", "on"]
        if overflow:
            arguments += ["--eawr-mod-root", str(mod or self.mod)]
        arguments += list(extra)
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", size,
                                 "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--", *arguments],
                                cwd=ROOT, capture_output=True, text=True, timeout=300, check=False)
        log = result.stdout + result.stderr
        (self.directory / (name + ".log")).write_text(log, encoding="utf-8")
        self.assertTrue(report.is_file(), log)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(result.returncode, 0, data.get("failure") or log)
        self.assertTrue(capture.is_file(), log)
        # #10764: a restyled button (the tray's handle) must not connect its hover signals again.
        self.assertNotIn("is already connected", log)
        return data, log

    def test_the_open_tray_holds_the_pointer_over_the_planet_menu_behind_it(self):
        # #8029: zoomed on a planet, the open tray overlaps the planet menu's buttons. The pointer over one of them is
        # the tray's: the hovered control is a tray control (a child of the tray's own layer, placed after both HUD shells)
        # and the planet-menu button behind it is not hovered, so no hover art and no popup reach through.
        data, _ = self.run_viewer("behind", overflow=True, space=True, open_tray=True, probe=True,
                                  extra=("--eawr-galactic-focus", "15", "--eawr-galactic-flight-ms", "750"))
        steps = json.loads((self.directory / "behind-steps.json").read_text(encoding="utf-8"))
        probe = next(step["probe"] for step in steps if "probe" in step)
        self.assertGreater(probe.get("behind", 0), 0, ("a planet-menu button lies under the open tray", probe))
        hovered = probe["hovered"]
        self.assertTrue(hovered["in_layer"], ("the tray holds the pointer: the hovered control is a child of the tray layer", probe))
        self.assertFalse(probe["target_hovered"], ("the planet-menu button behind the tray is not hovered", probe))
        self.assertFalse(probe["closed_hovered"]["in_layer"], ("with the tray closed it no longer holds the pointer over the planet view", probe))
        stack_popup = data["fleet_hud"]["stack_popup"]
        self.assertEqual(stack_popup["key"], 0, ("no fleet stack popup opens through the tray", stack_popup))

    def click_through_case(self, name, *, space, layer, mod):
        # Clicking the tray: a clicked run (press, release, double click, drag out of the tray, wheel; left, right and middle
        # button; on a card, a category header and an empty point of the panel) against an untouched run of the same start.
        # The planet view behind the tray gets no event (the count the planet view keeps of the mouse events it received
        # over the tray stays 0), and its selection, camera, drag and ground clicks are what the untouched run has.
        extra = ("--eawr-galactic-focus", "15", "--eawr-galactic-flight-ms", "750")
        quiet, _ = self.run_viewer(name + "-quiet", overflow=True, space=space, layer=layer, mod=mod, open_tray=True, extra=extra)
        data, _ = self.run_viewer(name, overflow=True, space=space, layer=layer, mod=mod, open_tray=True, plan=True, extra=extra)
        steps = json.loads((self.directory / (name + "-steps.json")).read_text(encoding="utf-8"))
        log = next(step["probe"] for step in steps if "probe" in step)
        self.assertEqual(data["build_tray"]["world_events_over_tray"], 0, (name, "the planet view got events over the tray"))
        self.assertEqual(data["map_input"]["selected"], quiet["map_input"]["selected"], (name, "the selection changed"))
        for key in ("eye", "target"):
            for now, before in zip(data["camera"][key], quiet["camera"][key]):
                self.assertAlmostEqual(now, before, places=3, msg=(name, "the camera moved", key))
        self.assertEqual(data["fleet_hud"]["drag"], quiet["fleet_hud"]["drag"], (name, "a drag started in the planet view"))
        self.assertEqual(data["ground_hud"]["clicks"], quiet["ground_hud"]["clicks"], (name, "the ground view got clicks"))
        self.assertEqual(set(log.get("targets", {})), {"card", "header", "background"}, (name, "the three click targets exist", log))
        self.assertGreater(log["events"], 100, (name, log))

    def test_clicks_on_the_open_tray_never_reach_the_planet_view(self):
        # #8029 (owner): the tray takes every click, double click, drag and wheel over it: the space and the ground tray, in
        # the Revised look (the bar's own shell art behind it) and with a component's art behind it (Back_Source Component).
        component = self.directory / "revised-component"
        layout = component / "Data/XML/RevisedBuildTray.xml"
        shutil.copytree(self.layer, component)
        text = layout.read_text(encoding="utf-8")
        self.assertIn("<Back_Source>Bar</Back_Source>", text)
        layout.write_text(text.replace("<Back_Source>Bar</Back_Source>",
                                       "<Back_Source>Component</Back_Source><Back_Component>tooltip_back</Back_Component>"),
                          encoding="utf-8")
        for look, layer in (("revised", self.layer), ("component", component)):
            for tab, space, mod in (("space", True, self.mod), ("ground", False, self.ground_mod)):
                self.click_through_case("click-%s-%s" % (look, tab), space=space, layer=layer, mod=mod)

    def test_the_bar_keeps_a_right_margin_at_every_window_size(self):
        # GHUD-S99 (#8022): the bar was clipped at the screen's right edge below a width and flush above it. Every drawn
        # control ends at least as far from the right edge as the first control starts from the left one, at the sizes
        # the owner plays (4:3 to ultrawide); the stock bar and the 16-slot bar of the overflow mod.
        sizes = ("1024x768", "1280x720", "1366x768", "1600x900", "1920x1080", "3440x1440")
        for overflow in (False, True):
            for size in sizes:
                width = int(size.split("x")[0])
                data, _ = self.run_viewer("margin-%s-%d" % (size, overflow), overflow=overflow, space=False, size=size)
                shown = [c["rect"] for c in data["command_bar"]["controls"] if c["visible"] and c["rect"][2] > 0]
                self.assertTrue(shown, (size, "the bar draws controls"))
                left_gap = min(rect[0] for rect in shown)
                right_gap = width - max(rect[0] + rect[2] for rect in shown)
                self.assertGreaterEqual(right_gap, left_gap - 0.5, (size, overflow, "right margin vs left", left_gap, right_gap))
                self.assertGreater(right_gap, 0.0, (size, overflow, "the bar ends inside the screen"))
                self.assertGreater(left_gap, 0.0, (size, overflow, "and starts inside it: the same margin on the left"))

    def test_a_fitting_planet_has_the_handle_without_a_count_and_the_bar_is_unchanged(self):
        data, _ = self.run_viewer("fitting", overflow=False, space=False)
        tray = data["build_tray"]
        self.assertTrue(tray["enabled"], tray)
        self.assertEqual(tray["omitted"], 0, "the stock start fits the bar")
        self.assertTrue(tray["handle"], "the handle is always there for a planet with choices")
        self.assertEqual(tray["handle_text"], "+", "no count when the bar omits nothing")
        self.assertFalse(tray["open"], tray)
        self.assertEqual(tray["entries"], 0, "closed: no entry is drawn")
        off, _ = self.run_viewer("fitting-off", overflow=False, space=False, switch=False)
        self.assertFalse(off["build_tray"]["handle"], off["build_tray"])
        self.assertEqual(data["command_bar"]["production_choices"], off["command_bar"]["production_choices"],
                         "the bar's cards are the same with the tray on and off")

    def test_a_fitting_planet_opens_the_tray_from_the_handle_and_the_key_with_the_bars_choices(self):
        data, _ = self.run_viewer("fits-open", overflow=False, space=False, open_tray=True,
                                  clicks=[{"key": "Tab"}, {"key": "Tab"}])
        steps = json.loads((self.directory / "fits-open-steps.json").read_text(encoding="utf-8"))
        self.assertEqual(len(steps), 2, steps)
        self.assertEqual(steps[0], {"handle": True, "panel": False}, "Tab closes the tray the handle opened")
        self.assertEqual(steps[1], {"handle": True, "panel": True}, "Tab opens it again with nothing omitted")
        tray = data["build_tray"]
        self.assertEqual(tray["omitted"], 0, tray)
        self.assertEqual(tray["handle_text"], "+", tray)
        self.assertTrue(tray["open"], tray)
        self.assertEqual((tray["handle_presses"], tray["key_presses"]), (1, 2), tray)
        bar = {card["type_id"] for card in data["command_bar"]["production_choices"]}
        self.assertTrue(bar, "the stock start has choices on the bar")
        self.assertEqual({entry["type_id"] for entry in tray["shown_entries"]}, bar,
                         "the tray lists the very choices the bar shows, grouped")

    def test_switch_off_builds_and_reports_nothing(self):
        data, log = self.run_viewer("off", overflow=True, space=True, switch=False, layer=self.broken_layer)
        tray = data["build_tray"]
        self.assertFalse(tray["enabled"], tray)
        self.assertFalse(tray["handle"], tray)
        self.assertNotIn("EAWR-UI-BUILD-TRAY", log, "off means no tray files are read past the layout and nothing is reported")
        # The same broken file with the switch on is reported.
        _, on_log = self.run_viewer("broken-on", overflow=True, space=True, layer=self.broken_layer)
        self.assertIn("EAWR-UI-BUILD-TRAY: invalid grouping file", on_log)

    def test_an_overflowing_planet_opens_the_tray_and_an_entry_buys_like_the_bar(self):
        opened, _ = self.run_viewer("open", overflow=True, space=True, open_tray=True)
        tray = opened["build_tray"]
        self.assertTrue(opened["command_bar"]["space_tab"], opened["command_bar"])
        self.assertGreater(tray["omitted"], 0, "tech 5 with a level 5 star base offers more space choices than the bar holds")
        self.assertTrue(tray["handle"] and tray["open"], tray)
        self.assertEqual(tray["handle_text"], "+%d" % tray["omitted"], "the handle counts what the bar omits")
        self.assertEqual(tray["handle_presses"], 1, tray)
        entries = tray["shown_entries"]
        self.assertEqual(len(entries), tray["entries"], tray)
        self.assertGreater(len(entries), tray["omitted"], "the tray lists every choice, not only the omitted ones")
        hits = {control["name"]: control["hit_rect"] for control in opened["command_bar"]["controls"]}
        bar = {card["type_id"]: dict(card, button_rect=hits.get(card["button"], card["button_rect"]))
               for card in opened["command_bar"]["production_choices"]}
        only_tray = next(entry for entry in entries if entry["type_id"] not in bar and entry["enabled"])
        both = next(entry for entry in entries if entry["type_id"] in bar and entry["enabled"] and bar[entry["type_id"]]["enabled"])

        bought, _ = self.run_viewer("buy", overflow=True, space=True, open_tray=True, clicks=[
            centre(only_tray["rect"]), centre(bar[both["type_id"]]["button_rect"]), centre(both["rect"])])
        # The session submits one order of its own at startup; each of the three clicks adds one (tray, bar, tray).
        self.assertEqual(bought["live_session"]["submitted_orders"] - opened["live_session"]["submitted_orders"], 3,
                         "one order per click")
        queued = [(row["domain"], row["type"], row["price"]) for row in bought["production_queues"]]
        self.assertIn(only_tray["type_id"], [row[1] for row in queued], "a choice the bar omits is bought from the tray")
        same = [row for row in queued if row[1] == both["type_id"]]
        self.assertEqual(len(same), 2, queued)
        self.assertEqual(same[0], same[1], "the tray entry queues exactly what the bar card queues")

    def test_numeric_space_classes_use_the_category_header(self):
        from tools.inventory.corpus import Corpus

        mod = self.directory / "numeric-class"
        shutil.copytree(self.mod, mod)
        source = Corpus(pathlib.Path(GAME_ROOT)).read_effective("foc", "data/xml/spaceunitsfrigates.xml")
        tree = ET.fromstring(source.data)
        changed = {}
        for node in tree:
            if not node.get("Name"):
                continue
            for child in list(node):
                if child.tag.lower() == "encyclopedia_unit_class":
                    node.remove(child)
            value = str(7 + len(changed) % 2)
            ET.SubElement(node, "Encyclopedia_Unit_Class").text = value
            changed[node.get("Name").lower()] = value
        (mod / "Data/XML/spaceunitsfrigates.xml").write_bytes(ET.tostring(tree, encoding="utf-8"))
        self.addCleanup(setattr, type(self), "_tab_points", getattr(type(self), "_tab_points", None))
        initial, _ = self.run_viewer("numeric-class-initial", overflow=True, space=False, mod=mod, size="1600x900")
        type(self)._tab_points = {control["name"]: centre(control["hit_rect"])
                                  for control in initial["command_bar"]["controls"] if control["name"].endswith("_tab")}
        data, _ = self.run_viewer("numeric-class", overflow=True, space=True, open_tray=True, mod=mod, size="1600x900")
        tray = data["build_tray"]
        self.assertEqual({changed[entry["type"].lower()] for entry in tray["shown_entries"]
                          if entry["type"].lower() in changed}, {"7", "8"}, tray)
        self.assertFalse(any(text.strip() in ("7", "8") for text in tray["header_texts"]), tray)

    def test_the_open_state_lasts_and_the_tray_key_acts_like_the_handle(self):
        """GBT-07: Tab closes and opens the tray like the handle; a planet tab whose choices fit the bar keeps the handle
        and the open tray (nothing omitted is no reason to hide them); a focused text field keeps the key."""
        ground, space = self.tab_point("b_planet_tab"), self.space_point()
        data, _ = self.run_viewer("open-state", overflow=True, space=True, open_tray=True, clicks=[
            {"key": "Tab"}, {"key": "Tab"}, ground, space, {"move": [640, 160]}, {"key": "F", "ctrl": True}, {"key": "Tab"}])
        steps = json.loads((self.directory / "open-state-steps.json").read_text(encoding="utf-8"))
        self.assertEqual(len(steps), 7, steps)
        self.assertEqual(steps[0], {"handle": True, "panel": False}, "Tab closes the open tray")
        self.assertEqual(steps[1], {"handle": True, "panel": True}, "Tab opens it again")
        self.assertEqual(steps[2], {"handle": True, "panel": True}, "the ground tab fits the bar: the handle and the open tray stay")
        self.assertEqual(steps[3], {"handle": True, "panel": True}, "back on the space tab the tray is still open")
        self.assertTrue(steps[5]["panel"] and steps[6]["panel"], "the planet search's text field keeps Tab")
        self.assertGreaterEqual(data["planet_search"]["opens"], 1, "Ctrl+F opened the planet search")
        tray = data["build_tray"]
        self.assertEqual((tray["handle_presses"], tray["key_presses"], tray["open"]), (1, 2, True), tray)

    def test_a_rebound_key_fires_and_is_ignored_with_modifiers_and_under_a_modal(self):
        """GBT-07: with the key rebound to B, Tab and Ctrl+B do nothing and B toggles, also on a tab whose choices fit
        the bar (the handle is there all the same); with the menu open (a modal) B does nothing."""
        ground, space = self.tab_point("b_planet_tab"), self.space_point()
        data, _ = self.run_viewer("rebound", overflow=True, space=True, open_tray=True, tray_key="B", clicks=[
            {"key": "Tab"}, {"key": "B", "ctrl": True}, {"key": "B"}, {"key": "B"}, ground, {"key": "B"}, space,
            {"key": "Escape"}, {"key": "B"}])
        steps = json.loads((self.directory / "rebound-steps.json").read_text(encoding="utf-8"))
        self.assertEqual(len(steps), 9, steps)
        self.assertTrue(steps[0]["panel"] and steps[1]["panel"], "Tab and Ctrl+B leave the tray as it is")
        self.assertEqual(steps[2], {"handle": True, "panel": False}, "the rebound key closes the tray")
        self.assertEqual(steps[3], {"handle": True, "panel": True}, "and opens it")
        self.assertEqual(steps[4], {"handle": True, "panel": True}, "the ground tab fits the bar: handle and tray stay")
        self.assertEqual(steps[5], {"handle": True, "panel": False}, "the key closes the tray there too")
        self.assertEqual(steps[6], {"handle": True, "panel": False}, "and the closed state is kept on the space tab")
        tray = data["build_tray"]
        self.assertEqual(tray["key_presses"], 3, "the three bare B presses with a handle and no modal count")

    def test_queued_items_are_never_covered_by_the_tray_and_never_cover_the_handle(self):
        """GBT-14 (owner pick B): with items queued, the queue strip the open tray would cover moves up above the tray,
        and no strip (space or land) covers the handle; closing the tray puts the strip back above the handle only."""
        opened, _ = self.run_viewer("queue-open", overflow=True, space=True, open_tray=True)
        cards = {control["name"]: control["hit_rect"] for control in opened["command_bar"]["controls"]}
        data, _ = self.run_viewer("queued", overflow=True, space=True, open_tray=True, clicks=[
            centre(cards["b_Create_00"]), centre(cards["b_Create_01"])])
        tray = data["build_tray"]
        self.assertTrue(tray["open"], tray)
        queue = [control for control in data["command_bar"]["controls"]
                 if control["name"].startswith("queue") and control["visible"]]
        self.assertGreaterEqual(len(queue), 2, "two items are queued and shown")

        def meets(a, b, slack=0.01):
            # The strip sits tight on what it clears (gap 0), and the report prints six significant digits: an overlap
            # under a hundredth of a pixel is that rounding, not a covered item.
            return a[2] > 0 and a[3] > 0 and b[2] > 0 and b[3] > 0 and a[0] < b[0] + b[2] - slack \
                and b[0] < a[0] + a[2] - slack and a[1] < b[1] + b[3] - slack and b[1] < a[1] + a[3] - slack
        for control in queue:
            self.assertFalse(meets(control["rect"], tray["panel_rect"]), f"the open tray covers {control}")
            self.assertFalse(meets(control["rect"], tray["handle_rect"]), f"{control} covers the handle")
        self.assertGreater(tray["queue_lift"][0], 0, "the space strip was lifted above the open tray")

        closed, _ = self.run_viewer("queued-closed", overflow=True, space=True, open_tray=True, clicks=[
            centre(cards["b_Create_00"]), centre(cards["b_Create_01"]), {"key": "Tab"}])
        tray = closed["build_tray"]
        self.assertFalse(tray["open"], tray)
        for control in closed["command_bar"]["controls"]:
            if control["name"].startswith("queue") and control["visible"]:
                self.assertFalse(meets(control["rect"], tray["handle_rect"]), f"{control} covers the handle")
        shown = [control["rect"] for control in closed["command_bar"]["controls"]
                 if control["name"].startswith("queue") and control["visible"]]
        handle = tray["handle_rect"]
        if tray["queue_lift"][0] > 0:
            bottom = max(rect[1] + rect[3] for rect in shown if rect[0] < handle[0] + handle[2] and handle[0] < rect[0] + rect[2])
            self.assertTrue(handle[1] - 12 <= bottom <= handle[1] + 0.01,  # 0.01: the report's six-digit rounding
                            f"closed, the strip is lifted just clear of the handle (bottom {bottom}, handle top {handle[1]})")

    def test_a_queued_strip_clears_the_always_shown_handle_on_a_fitting_planet(self):
        """GBT-02, GBT-14 (owner, 2026-11-19): on a planet whose choices all fit the bar the handle is shown all the same;
        a queue strip that would sit under it moves up to clear it, closed and open. The capture
        (fits-queued.png beside the report) is the eye check of that case."""
        opened, _ = self.run_viewer("fits-queue-open", overflow=False, space=False)
        cards = {control["name"]: control["hit_rect"] for control in opened["command_bar"]["controls"]}
        data, _ = self.run_viewer("fits-queued", overflow=False, space=False, open_tray=True, clicks=[
            centre(cards["b_Create_00"]), centre(cards["b_Create_01"]), {"key": "Tab"}])
        tray = data["build_tray"]
        self.assertEqual(tray["omitted"], 0, tray)
        self.assertTrue(tray["handle"] and not tray["open"], tray)
        queue = [control for control in data["command_bar"]["controls"]
                 if control["name"].startswith("queue") and control["visible"]]
        self.assertGreaterEqual(len(queue), 1, "something is queued and shown")
        for control in queue:
            a, b = control["rect"], tray["handle_rect"]
            self.assertFalse(a[0] < b[0] + b[2] and b[0] < a[0] + a[2] and a[1] < b[1] + b[3] and b[1] < a[1] + a[3],
                             f"{control} covers the handle")

    def check_header_labels(self, name, tray):
        """#8031, #8159: every category name rides above the first icon of its own group (GBT-06): no label rect intersects
        any entry's frame, the first entry of the group at the label's left edge starts below the label's bottom, the label
        is nearer to that entry than to the icon row above it, and its strip is the line the label draws."""
        self.assertTrue(tray["open"], (name, tray))
        headers, entries = tray["header_rects"], [entry["rect"] for entry in tray["shown_entries"]]
        self.assertTrue(headers and entries, (name, "the tray shows category labels over entries", tray))
        # GBT-05: no two identical headers in one tray (a class group worded like a category is merged into it, #8160).
        texts = tray["header_texts"]
        # GBT-05 (#8361): the stock trays keep their fine rows, never the broad fallback.
        self.assertIs(tray["broad_rows"], False, (name, "the stock tray fell back to the broad rows", texts))
        self.assertEqual(len(texts), len(headers), (name, texts))
        self.assertEqual(len(texts), len({text.lower() for text in texts}), (name, "two labels read the same", texts))
        for header in headers:
            # A label has the height of its text (a HUD text's own minimum height is 0: #8159 laid every label out with a
            # zero-height strip, half over the icons below it).
            self.assertGreaterEqual(header[3], tray["header_text_pixels"] - 0.5,
                                    (name, "a label strip is shorter than the text it draws", header, tray["compact"]))
            # The strip is exactly the line the labels draw, at the full and at the compact size step alike: the compact
            # step used to shrink it to 0.8 of that line (the review of #8179), which the glyph bound above cannot see.
            self.assertGreaterEqual(tray["header_line_pixels"], tray["header_text_pixels"] - 0.5, (name, tray["header_line_pixels"]))
            self.assertAlmostEqual(header[3], tray["header_line_pixels"], delta=0.5,
                                   msg=(name, "a label strip is not the line the label draws", header, tray["compact"]))
            for entry in entries:
                apart = (header[0] + header[2] <= entry[0] + 0.5 or entry[0] + entry[2] <= header[0] + 0.5
                         or header[1] + header[3] <= entry[1] + 0.5 or entry[1] + entry[3] <= header[1] + 0.5)
                self.assertTrue(apart, (name, "a label sits on an icon frame", header, entry))
            own = [entry for entry in entries if abs(entry[0] - header[0]) <= 1.0 and entry[1] >= header[1] + header[3] - 0.5]
            self.assertTrue(own, (name, "no icon of the label's group starts below it", header))
            below = min(entry[1] for entry in own) - (header[1] + header[3])
            self.assertGreater(below, 0.5, (name, "the label touches its own icons: no lift", header))
            over = [entry for entry in entries if entry[1] + entry[3] <= header[1] + 0.5
                    and entry[0] < header[0] + header[2] and header[0] < entry[0] + entry[2]]
            if over:
                gap = header[1] - max(entry[1] + entry[3] for entry in over)
                self.assertGreaterEqual(gap, 2.0 * below - 0.5, (name, "the label hugs the row above, not its own icons", header))

    def test_header_labels_sit_above_their_row_and_never_on_an_icon_frame_on_the_space_and_the_ground_tray(self):
        # The extra window is the ground tab (the space tab's click point is read at 1280x720).
        trays = {}
        for name, mod, space, size in (("labels-space", self.mod, True, "1280x720"), ("labels-ground", self.ground_mod, False, "1280x720"),
                                       ("labels-ground-small", self.ground_mod, False, "1024x768")):
            data, _ = self.run_viewer(name, overflow=True, space=space, open_tray=True, mod=mod, size=size)
            trays[name] = data["build_tray"]
            self.assertFalse(trays[name]["compact"], (name, "the full size step fits the free height"))
            self.check_header_labels(name, trays[name])
        # The compact size step: the same space tray under a layer whose galaxy top limit leaves 90 percent of the full tray's
        # height, so the full step no longer fits and the packer takes the compact one (the handle is 48 reference
        # units wide, which gives the reference scale).
        full = trays["labels-space"]
        ui = full["handle_rect"][2] / 48.0
        panel = full["panel_rect"]
        limit = (panel[1] + panel[3] - 0.9 * panel[3]) / ui
        layer = self.directory / "revised-compact"
        shutil.copytree(self.layer, layer)
        path = layer / "Data/XML/RevisedBuildTray.xml"
        text = path.read_text(encoding="utf-8")
        self.assertIn("<Max_Rows>", text)
        top_limit = "<Galaxy_Top_Limit><Y>%.2f</Y></Galaxy_Top_Limit>" % limit
        path.write_text(text.replace("<Max_Rows>", top_limit + "<Max_Rows>", 1), encoding="utf-8")
        data, _ = self.run_viewer("labels-space-compact", overflow=True, space=True, open_tray=True, mod=self.mod, layer=layer)
        compact = data["build_tray"]
        self.assertTrue(compact["compact"], ("the compact size step was not taken", compact["panel_rect"], panel))
        self.check_header_labels("labels-space-compact", compact)

    def test_the_land_strip_is_never_covered_on_the_ground_tab(self):
        """GBT-14 on the GROUND tab: with the stock ground factories at Coruscant the ground list overflows; land units
        queued with the tray open: no visible land-strip slot meets the tray or the handle."""
        opened, _ = self.run_viewer("ground-open", overflow=True, space=False, open_tray=True, mod=self.ground_mod)
        tray = opened["build_tray"]
        self.assertFalse(opened["command_bar"]["space_tab"], "the ground tab is shown")
        self.assertGreater(tray["omitted"], 0, "the ground list overflows the bar")
        self.assertTrue(tray["open"], tray)
        cards = {control["name"]: control["hit_rect"] for control in opened["command_bar"]["controls"]}
        data, _ = self.run_viewer("ground-queued", overflow=True, space=False, open_tray=True, mod=self.ground_mod, clicks=[
            centre(cards["b_Create_00"]), centre(cards["b_Create_01"])])
        tray = data["build_tray"]
        land = [control for control in data["command_bar"]["controls"] if control["name"].startswith("queue")
                and control["visible"]]
        self.assertGreaterEqual(len(land), 1, "land units are queued and shown")
        for control in land:
            for other, what in ((tray["panel_rect"], "the open tray"), (tray["handle_rect"], "the handle")):
                # Under a hundredth of a pixel is the report's six-digit rounding, not an overlap (strips sit tight, gap 0).
                rect, slack = control["rect"], 0.01
                meets = rect[0] < other[0] + other[2] - slack and other[0] < rect[0] + rect[2] - slack \
                    and rect[1] < other[1] + other[3] - slack and other[1] < rect[1] + rect[3] - slack
                self.assertFalse(meets and other[2] > 0, f"{control} meets {what}")

    def test_the_panel_wears_the_bars_art_its_entries_are_three_quarters_and_the_handle_closes_and_opens_it(self):
        """GBT-06, GBT-07, GBT-10 (slice 6b): the shipped layout draws the panel from the bar's own shell art, sizes it
        automatically from the bar's width and shows the entries at 75 percent. It has no close button of its own (#8277):
        the handle closes it and opens it again, like the tray key, on the space and the ground tab."""
        data, _ = self.run_viewer("look", overflow=True, space=True, open_tray=True)
        tray = data["build_tray"]
        self.assertTrue(tray["open"], tray)
        self.assertEqual(tray["backdrop"]["source"], "bar", "the back is the bar's own shell art, no named component")
        self.assertGreater(tray["backdrop"]["back_layers"], 0, tray["backdrop"])
        self.assertGreater(tray["backdrop"]["frame_layers"], 0, "the stock bar has art just above its slots for the frame")
        self.assertEqual(tray["width_mode"], "auto", tray)
        self.assertLessEqual(tray["rows"], 7, "the 7-row budget")
        self.assertEqual(tray["lost"], 0, "every choice has a place: the rows fill, then the panel widens")
        panel, bar = tray["panel_rect"], tray["bar_rect"]
        # #7952: the panel ends at the planet info card, whose left edge the stock layout gives.
        card_left = tray["planet_info_left"]
        self.assertGreater(card_left, bar[0], "the stock bar has a planet info card right of the bar's start")
        self.assertLessEqual(panel[0] + panel[2], card_left + 0.5, "the tray never reaches into the planet info card")
        # Auto is the whole span to the card (at most 60 percent of the 1280 px view), whatever the bar's own width.
        span = min(card_left, bar[0] + 0.6 * 1280, 1280) - bar[0]
        self.assertAlmostEqual(panel[2], span, delta=0.5, msg=f"the tray fills the span to the planet info card: {panel} vs {span}")
        self.assertLessEqual(panel[0] + panel[2], 1280 + 0.5, "and never leaves the view")
        sample = tray["backdrop"]["back_sample"]
        self.assertTrue(bar[0] - 0.5 <= sample[0] < sample[1] <= bar[0] + bar[2] + 0.5,
                        f"the back samples only bar art inside the bar's own span (#7952): {sample} of {bar}")
        self.assertAlmostEqual(panel[0], bar[0], delta=0.5, msg="the panel starts at the bar's left edge")
        # GHUD-S74 (#7956): each bar card's icon draws at its own texture size times one factor (the component Scale at
        # this UI scale), centred on the card, aspect kept; never stretched to the card.
        factors = set()
        for choice in data["command_bar"]["production_choices"]:
            texture, icon = choice["icon_texture_size"], choice["icon_rect"]
            if not texture[0] or not texture[1]:
                continue
            fx, fy = icon[2] / texture[0], icon[3] / texture[1]
            self.assertAlmostEqual(fx, fy, delta=0.01, msg=f"aspect kept: {choice['icon']} {texture} drawn {icon}")
            factors.add(round(fx, 2))
            bar_card = next(control["rect"] for control in data["command_bar"]["controls"] if control["name"] == choice["button"])
            self.assertAlmostEqual(icon[0] + icon[2] / 2, bar_card[0] + bar_card[2] / 2, delta=0.6, msg=f"centred: {choice}")
            self.assertAlmostEqual(icon[1] + icon[3] / 2, bar_card[1] + bar_card[3] / 2, delta=0.6, msg=f"centred: {choice}")
        self.assertEqual(len(factors), 1, f"one size factor for every icon, so none is fitted to the card: {factors}")
        card = next(control["rect"] for control in data["command_bar"]["controls"] if control["name"] == "b_Create_00")
        scale = tray["entry_scale"]
        self.assertIn(scale, (0.75, 0.6), tray)
        for entry in tray["shown_entries"]:
            self.assertAlmostEqual(entry["rect"][2], card[2] * scale, delta=0.5, msg=entry)
            self.assertAlmostEqual(entry["rect"][3], card[3] * scale, delta=0.5, msg=entry)
            self.assertTrue(panel[0] - 0.5 <= entry["rect"][0] and entry["rect"][0] + entry["rect"][2] <= panel[0] + panel[2] + 0.5,
                            entry)
        self.assertNotIn("close", tray, "the tray has no close button of its own (#8277)")

        # The handle (the bottom left control) closes and opens the tray with the mouse, and the tray key does the same, on
        # the space tab and on the ground tab (each with its own overflowing list).
        for name, space, mod in (("toggle-space", True, self.mod), ("toggle-ground", False, self.ground_mod)):
            shown, _ = self.run_viewer(name + "-probe", overflow=True, space=space, open_tray=True, mod=mod)
            point = centre(shown["build_tray"]["handle_rect"])
            done, _ = self.run_viewer(name, overflow=True, space=space, open_tray=True, mod=mod,
                                      clicks=[point, point, {"key": "Tab"}, {"key": "Tab"}])
            steps = json.loads((self.directory / (name + "-steps.json")).read_text(encoding="utf-8"))
            self.assertEqual(len(steps), 4, (name, steps))
            self.assertEqual(steps[0], {"handle": True, "panel": False}, (name, "a click on the handle closes the tray"))
            self.assertEqual(steps[1], {"handle": True, "panel": True}, (name, "and opens it again"))
            self.assertEqual(steps[2], {"handle": True, "panel": False}, (name, "the tray key closes it"))
            self.assertEqual(steps[3], {"handle": True, "panel": True}, (name, "and opens it again"))
            self.assertEqual((done["build_tray"]["handle_presses"], done["build_tray"]["key_presses"]), (3, 2), done["build_tray"])

    def test_the_handle_hovers_like_the_cards_and_never_swaps_its_pad_for_overlay_art(self):
        """#10333: the bar's rollover art is an overlay on the pad (the cards add it); the handle once set it as the pad's
        hover texture, so the handle went transparent under the pointer. The hovered handle keeps its pad."""
        shown, _ = self.run_viewer("handle-hover-probe", overflow=True, space=True, open_tray=True)
        point = centre(shown["build_tray"]["handle_rect"])
        self.run_viewer("handle-hover", overflow=True, space=True, open_tray=True, press_handle=False,
                        clicks=[{"move": point}])
        steps = json.loads((self.directory / "handle-hover-steps.json").read_text(encoding="utf-8"))
        self.assertFalse(steps[0]["swaps_pad"], steps)

    def replaced(self, name, *, overflow, space, **options):
        return self.run_viewer(name, overflow=overflow, space=space, default=True, open_tray=True, press_handle=False,
                               **options)

    def test_verification_compares_the_bar_after_tray_layout(self):
        """GBV-01: the paused fixture redraws the same bar under the replacing tray."""
        data, _ = self.run_viewer("verify-replaced", overflow=False, space=False, default=True, campaign="synthetic",
                                  extra=("--eawr-galactic-hud-fixture", "production", "--eawr-galactic-hud-verify", "yes",
                                         "--eawr-galactic-queue", "E_Ground_Barracks", "--eawr-galactic-queue-planet", "101"))
        self.assertTrue(data["build_tray"]["replacing"])
        self.assertGreater(data["build_tray"]["entries"], 0)
        order, = data["production_queues"]
        slot, = data["command_bar"]["queue_slots"]
        self.assertFalse(slot["space"])
        self.assertEqual(slot["build_id"], order["build_id"])
        work = data["hud_work"]
        self.assertGreater(work["updates"], work["command_updates"] + 1)
        self.assertGreater(work["verify_checks"], 0)
        self.assertEqual(work["verify_mismatches"], 0, work["verify_detail"])

    def test_the_replacing_tray_is_two_rows_in_the_slots_place_and_buys_like_the_bar(self):
        """GBT-15: with the shipped layer untouched the tray takes the slots' place, collapsed to two rows with the
        no card counting what they leave out; a card buys, the handle and the key expand it to every choice."""
        data, _ = self.replaced("replace", overflow=True, space=True)
        tray = data["build_tray"]
        self.assertTrue(tray["replacing"] and tray["handle"] and not tray["open"], tray)
        self.assertEqual(tray["rows"], 2, tray)
        panel, bar = tray["panel_rect"], tray["bar_rect"]
        self.assertAlmostEqual(panel[0], bar[0], delta=0.5, msg="the tray starts at the slot box")
        self.assertAlmostEqual(panel[1] + panel[3], bar[1] + bar[3], delta=0.5, msg="and ends on its bottom edge")
        self.assertGreaterEqual(panel[3], bar[3] - 0.5, "the tray covers the slots")
        self.assertAlmostEqual(panel[2], tray["full_width"], delta=0.5, msg="stock: the bar is the normal width")
        self.assertGreater(tray["hidden"], 0, "an 8-slot bar's two rows cannot hold the tech 5 space list")
        self.assertNotIn("overflow_rect", tray, "no +N card (legacy #10293)")
        handle = tray["handle_rect"]
        self.assertAlmostEqual(handle[0] + handle[2] / 2, panel[0] + panel[2] / 2, delta=1.0, msg="a tab in the middle")
        self.assertAlmostEqual(handle[1] + handle[3], panel[1], delta=0.5, msg="on the tray's top edge")
        for entry in tray["shown_entries"]:
            rect = entry["rect"]
            self.assertTrue(panel[0] - 0.5 <= rect[0] and rect[0] + rect[2] <= panel[0] + panel[2] + 0.5, entry)
        strip = tray["queue_strip"]
        self.assertTrue(strip["active"] and strip["height"] > 0, strip)
        self.assertEqual([c for c in data["command_bar"]["controls"] if c["name"].startswith("queue") and c["visible"]], [],
                         "the strip stands in for the bar's queue slots (GBT-19)")
        card = next(entry for entry in tray["shown_entries"] if entry["enabled"])
        # A choice the two rows leave out holds its bar slot on the handle, where a tutorial arrow for it points.
        self.assertTrue(tray["parked_slots"], "some hidden choice holds a slot of the bar")
        for rect in tray["parked_slots"]:
            for now, wanted in zip(centre(rect), centre(handle)):
                self.assertAlmostEqual(now, wanted, delta=1.0, msg=(rect, handle))
        # The pointer over a card adds the bar's mouse-over art; it does not swap the card's pad away.
        self.replaced("replace-hover", overflow=True, space=True, clicks=[{"move": centre(card["rect"])}])
        hovered = json.loads((self.directory / "replace-hover-steps.json").read_text(encoding="utf-8"))
        self.assertFalse(hovered[0]["swaps_pad"], hovered)
        total = len(tray["shown_entries"]) + tray["hidden"]

        bought, _ = self.replaced("replace-buy", overflow=True, space=True,
                                  clicks=[centre(card["rect"]), centre(tray["handle_rect"])])
        self.assertEqual(bought["live_session"]["submitted_orders"] - data["live_session"]["submitted_orders"], 1,
                         "one click on a card, one order")
        self.assertIn(card["type_id"], [row["type"] for row in bought["production_queues"]])
        expanded = bought["build_tray"]
        self.assertTrue(expanded["open"] and expanded["replacing"], expanded)
        self.assertEqual(expanded["hidden"], 0, expanded)
        self.assertEqual(len(expanded["shown_entries"]), total, "expanded shows every choice")
        self.assertAlmostEqual(expanded["panel_rect"][2], panel[2], delta=0.5, msg="expanding keeps the width")

        keyed, _ = self.replaced("replace-keys", overflow=True, space=True,
                                 clicks=[centre(handle), {"key": "Tab"}, {"key": "Tab"}])
        steps = json.loads((self.directory / "replace-keys-steps.json").read_text(encoding="utf-8"))
        self.assertEqual(len(steps), 3, steps)
        self.assertTrue(all(step["panel"] and step["handle"] for step in steps), "collapsed or expanded, the tray stays")
        self.assertTrue(keyed["build_tray"]["open"], "the handle expanded it and the key toggled twice")

    def test_the_replacing_tray_stacks_the_queue_and_a_right_click_takes_the_last_of_a_stack(self):
        """GBT-19 to GBT-22: the same unit bought three times is one slot on the tray's top edge; a left click removes
        nothing, the hover shows the entry a right click would remove, and the right click removes that one and refunds
        its stored price."""
        data, _ = self.replaced("queue-cards", overflow=True, space=True, mod=self.queue_mod)
        card = next(entry for entry in data["build_tray"]["shown_entries"]
                    if entry["enabled"] and entry["price"] and "squadron" in entry["type"].lower())
        buy = [centre(card["rect"])] * 3
        plain, _ = self.replaced("queue-plain", overflow=True, space=True, clicks=buy)
        self.assertEqual([slot["count"] for slot in plain["build_tray"]["queue_strip"]["slots"]], [1, 1, 1])
        bought, _ = self.replaced("queue-stack", overflow=True, space=True, mod=self.queue_mod, clicks=buy)
        tray = bought["build_tray"]
        queued = [row for row in bought["production_queues"] if row["type"] == card["type_id"]]
        self.assertEqual(len(queued), 3, bought["production_queues"])
        before, after = data["build_tray"]["queue_strip"], tray["queue_strip"]
        self.assertEqual((after["art_builds"], after["bar_art_reads"]), (before["art_builds"], 1),
                         "new publications and a new queue redraw no art and read the bar's textures once")
        self.assertGreater(after["fills"], before["fills"], "the slots follow the queue")
        slots = tray["queue_strip"]["slots"]
        self.assertEqual(len(slots), 1, slots)
        stack = slots[0]
        self.assertEqual((stack["space"], stack["slot"], stack["count"], stack["more"]), (True, 0, 3, 0), stack)
        self.assertEqual(stack["build_ids"], [row["build_id"] for row in queued], stack)
        self.assertIsNotNone(stack["percent"], "the front's progress is on its stack")
        self.assertLessEqual(stack["rect"][1] + stack["rect"][3], tray["panel_rect"][1] + 0.5, "the strip rests on the tray")
        at = centre(stack["rect"])

        left, _ = self.replaced("queue-left", overflow=True, space=True, mod=self.queue_mod, clicks=[*buy, at])
        self.assertEqual(left["live_session"]["submitted_orders"], bought["live_session"]["submitted_orders"],
                         "a left click cancels nothing")

        # The steps count frames and the card waits in seconds: a fast host needs the pointer to stay for many steps.
        hovered, _ = self.replaced("queue-hover", overflow=True, space=True, mod=self.queue_mod, clicks=[*buy] + [{"move": at}] * 25)
        popup = hovered["queue_encyclopedia"]["tooltip"]
        self.assertIsNotNone(popup, "the stack opens the queue card")
        self.assertEqual(popup["price"], queued[-1]["price"], "of the entry a right click removes")

        cancelled, _ = self.replaced("queue-cancel", overflow=True, space=True, mod=self.queue_mod, clicks=[*buy, {"right": at}])
        self.assertEqual(cancelled["live_session"]["submitted_orders"], bought["live_session"]["submitted_orders"] + 1)
        self.assertEqual([row["build_id"] for row in cancelled["production_queues"]], [row["build_id"] for row in queued[:2]],
                         "the last entry of the stack went; the front and its progress stay")
        self.assertEqual(int(cancelled["command_bar"]["account"]), int(bought["command_bar"]["account"]) + queued[-1]["price"],
                         "refunded its stored price")
        self.assertEqual(cancelled["build_tray"]["queue_strip"]["slots"][0]["count"], 2)
        self.assertEqual(cancelled["build_tray"]["queue_strip"]["cancels"], 1)

    def test_right_release_after_a_queue_refill_keeps_the_replacement(self):
        """GBT-22: the real button stays down while its purchase disappears and the strip refills."""
        from tools.inventory.census_catalog import Catalog
        cards, _ = self.replaced("held-cards", overflow=True, space=True)
        choices = [entry for entry in cards["build_tray"]["shown_entries"]
                   if entry["enabled"] and entry["price"] and "squadron" in entry["type"].lower()]
        first, second = choices[0], next(row for row in choices if row["type_id"] != choices[0]["type_id"])
        # Finish A promptly after unpausing, leaving B in place for the release.
        quick = self.directory / "mod-quick"
        shutil.copytree(self.mod, quick)
        catalog = Catalog(GAME_ROOT)
        path = catalog.resolve(first["type"])["source"]
        tree, _ = catalog.read(path)
        unit = next(node for node in tree if node.get("Name", "").lower() == first["type"].lower())
        for old in unit.findall("Build_Time_Seconds"):
            unit.remove(old)
        ET.SubElement(unit, "Build_Time_Seconds").text = "1"
        target = quick / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(ET.tostring(tree, encoding="utf-8"))
        for overflow, mod, count in ((False, quick, 2), (True, self.queue_mod, 8)):
            with self.subTest(overflow=overflow):
                name = "held-more" if overflow else "held-front"
                buys = [centre((first if i % 2 == 0 else second)["rect"]) for i in range(count)]
                before, _ = self.replaced(name + "-before", overflow=True, space=True, mod=mod, clicks=buys)
                queue = before["production_queues"]
                self.assertEqual(len(queue), count)
                self.assertEqual(before["build_tray"]["queue_strip"]["slots"][-1]["more"], 2 if overflow else 0)
                after, _ = self.replaced(name, overflow=True, space=True, mod=mod,
                                         clicks=[*buys, {"hold_queue": True, "overflow": overflow}])
                steps = json.loads((self.directory / (name + "-steps.json")).read_text(encoding="utf-8"))
                held = next(step for step in steps if "pressed" in step)
                self.assertEqual(held, {"pressed": True, "still_down": True, "released": True})
                strip = after["build_tray"]["queue_strip"]
                self.assertEqual(strip["cancels"], int(overflow), "only the first rapid click can issue a cancel")
                self.assertEqual(strip["slots"][-1]["more"], 0)
                survivors = queue[:-1] if overflow else queue[1:]
                self.assertEqual([row["build_id"] for row in after["production_queues"]],
                                 [row["build_id"] for row in survivors])

    def test_the_plus_n_slot_lists_what_is_behind_it_and_a_right_click_takes_the_last_entry(self):
        """GBT-21: with more stacks than slots the seventh slot is +N; its hover card lists the hidden entries by type
        and a right click removes the last entry of the queue, one per click, and refunds its stored price."""
        data, _ = self.replaced("plus-n-cards", overflow=True, space=True, mod=self.queue_mod)
        cards = [entry for entry in data["build_tray"]["shown_entries"]
                 if entry["enabled"] and entry["price"] and "squadron" in entry["type"].lower()]
        first, second = cards[0], next(entry for entry in cards if entry["type_id"] != cards[0]["type_id"])
        buy = [centre((first if index % 2 == 0 else second)["rect"]) for index in range(10)]
        bought, _ = self.replaced("plus-n-bought", overflow=True, space=True, mod=self.queue_mod, clicks=buy)
        queued = bought["production_queues"]
        self.assertEqual(len(queued), 10, queued)
        slots = bought["build_tray"]["queue_strip"]["slots"]
        self.assertEqual(len(slots), 7, slots)
        more = slots[6]
        self.assertEqual(more["more"], 4, more)
        at = centre(more["rect"])

        # A left click removes nothing.
        left, _ = self.replaced("plus-n-left", overflow=True, space=True, mod=self.queue_mod, clicks=[*buy, at])
        self.assertEqual(left["live_session"]["submitted_orders"], bought["live_session"]["submitted_orders"])

        # The pointer over +N opens a card that names the hidden entries.
        hovered, _ = self.replaced("plus-n-hover", overflow=True, space=True, mod=self.queue_mod,
                                   clicks=[*buy] + [{"move": at}] * 25)
        card = hovered["encyclopedia"]
        self.assertTrue(card["visible"], card)
        self.assertEqual(card["title"], "+4", card)
        lines = card["body"].splitlines()
        self.assertEqual(len(lines), 3, lines)
        self.assertEqual(sorted(line.split(" x ")[0] for line in lines[:2]), ["2", "2"], lines)
        last_name = lines[1].split(" x ", 1)[1]
        self.assertEqual(lines[2], f"Right-click to cancel {last_name} (refund {queued[-1]['price']})")

        # A right click takes the last entry and refunds its price; the next click takes the one before it.
        cancelled, _ = self.replaced("plus-n-cancel", overflow=True, space=True, mod=self.queue_mod,
                                     clicks=[*buy, {"right": at}])
        self.assertEqual(cancelled["live_session"]["submitted_orders"], bought["live_session"]["submitted_orders"] + 1)
        self.assertEqual([row["build_id"] for row in cancelled["production_queues"]],
                         [row["build_id"] for row in queued[:-1]], "only the last entry went")
        self.assertEqual(int(cancelled["command_bar"]["account"]), int(bought["command_bar"]["account"]) + queued[-1]["price"])
        self.assertEqual(cancelled["build_tray"]["queue_strip"]["slots"][6]["more"], 3)

    def test_the_replacing_tray_stays_when_no_planet_is_selected(self):
        """GBT-27 (owner, 2026-12-23): a click on empty space clears the selection, and the stock bar's tray stays where it
        was, empty: the same panel with its queue strip, no handle, and none of the bar's own queue slots."""
        planet, _ = self.replaced("none-planet", overflow=True, space=True)
        self.assertNotEqual(planet["map_input"]["selected"], 0, "the start selects the home planet")
        data, log = self.replaced("none", overflow=True, space=True, clicks=[(-10000, -10000)])
        self.assertNotIn("the bar has no shell art", log, "the tray waits until the bar has placed its slots")
        self.assertEqual(data["map_input"]["selected"], 0, "a click that hits nothing clears the selection")
        before, tray = planet["build_tray"], data["build_tray"]
        self.assertTrue(tray["replacing"], ("the original bar came back", tray))
        for now, was in zip(tray["panel_rect"], before["panel_rect"]):
            self.assertAlmostEqual(now, was, delta=0.5, msg=(tray["panel_rect"], before["panel_rect"]))
        self.assertEqual((tray["handle"], tray["shown_entries"], tray["hidden"]), (False, [], 0), tray)
        self.assertTrue(tray["queue_strip"]["active"], tray["queue_strip"])
        self.assertEqual([c for c in data["command_bar"]["controls"] if c["name"].startswith("queue") and c["visible"]], [],
                         "the strip stands in for the bar's queue slots (GBT-19)")

    def test_the_replacing_tray_narrows_to_the_layers_normal_width_and_a_layout_error_keeps_the_bar(self):
        """GBT-16, GBT-15: a layer's Normal_Width narrows the tray and the bar plate stops there; an invalid layout file
        in a higher layer keeps the original bar with the add-on tray."""
        layer = self.directory / "revised-narrow"
        shutil.copytree(self.layer, layer)
        path = layer / "Data/XML/RevisedBuildTray.xml"
        text = path.read_text(encoding="utf-8")
        self.assertIn("<Max_Rows>", text)
        path.write_text(text.replace("<Max_Rows>", "<Normal_Width>500</Normal_Width><Max_Rows>", 1), encoding="utf-8")
        data, _ = self.replaced("replace-narrow", overflow=False, space=False, layer=layer)
        tray = data["build_tray"]
        self.assertTrue(tray["replacing"], tray)
        self.assertEqual(tray["hidden"], 0, tray)
        self.assertLess(tray["panel_rect"][2], tray["full_width"] - 1, "the few stock choices need less than the bar")
        self.assertAlmostEqual(tray["panel_rect"][2], tray["normal_width"], delta=0.5, msg=tray)
        self.assertGreater(tray["art_holes"], 0, "the bar plate is not drawn past the tray")

        mod = self.directory / "mod-broken-layout"
        shutil.copytree(self.mod, mod)
        (mod / "Data/XML/RevisedBuildTray.xml").write_text("<Not_A_Tray/>", encoding="utf-8")
        data, log = self.replaced("replace-broken", overflow=True, space=True, mod=mod)
        tray = data["build_tray"]
        self.assertIn("EAWR-UI-BUILD-TRAY: invalid layout file", log)
        self.assertFalse(tray["replacing"], tray)
        self.assertTrue(tray["handle"], tray)
        self.assertEqual((tray["art_holes"], tray["riding"]), (0, []), tray)

    def layered_mod(self, stock):
        """A copy of the mod whose bar has SHELL_LAYERS more meshes behind its slots and under its queue places. `stock` is the
        report of a run without them, for where those are."""
        from tools.inventory.corpus import Corpus

        corpus = Corpus(pathlib.Path(GAME_ROOT))
        components = ET.fromstring(corpus.read_effective("foc", "data/xml/commandbarcomponents.xml").data)
        shell = next(node for node in components if node.get("Name", "").lower() == "i_main_commandbar")
        model = next(node.text.strip() for node in shell if node.tag.lower() == "model_name")
        # UI-L1 at 1280x720: the shell's origin in the lower-left corner, 720/768 pixels a unit.
        scale, height = 720 / 768, 720
        bar = stock["build_tray"]["bar_rect"]
        places = [control["rect"] for control in stock["command_bar"]["controls"] if control["name"].startswith("queue")]
        self.assertTrue(places, "the stock bar has queue places")
        # Up to 25 units below the queue places: over the cells of their lights, not over the places themselves (GBT-23).
        top = (height - max(centre(rect)[1] for rect in places)) / scale - 25
        left = min(rect[0] for rect in [bar, *places]) / scale
        right = max(rect[0] + rect[2] for rect in [bar, *places]) / scale
        bottom = (height - bar[1] - bar[3]) / scale
        self.assertGreater(top, (height - bar[1]) / scale, "the queue places stand above the slots")
        mod = self.directory / "mod-layers"
        shutil.copytree(self.mod, mod)
        models, textures = mod / "Data/Art/Models", mod / "Data/Art/Textures"
        models.mkdir(parents=True)
        textures.mkdir(parents=True)
        source = corpus.read_effective("foc", "data/art/models/" + model.lower())
        (models / model).write_bytes(shell_with_layers(source.data, (left, bottom, right, top)))
        for name, colour in (("top", TOP_COLOUR), ("covered", COVERED_COLOUR)):
            (textures / f"eawr_layer_{name}.dds").write_bytes(scene_fixture.dds_bytes((*colour, 255)))
        return mod

    def test_a_bar_with_many_layers_keeps_their_order_in_the_tray_and_its_queue_strip(self):
        """HCB-09a (#12970): a mod's bar with 20 more meshes behind its slots. The tray's back and frame and the queue strip copy
        each of them; only the top one's colour may show."""
        from PIL import Image

        stock, _ = self.replaced("layers-stock", overflow=True, space=True)
        # Without the shipped layout's queue panels, so the strip copies the art under the queue places, mesh by mesh (GBT-23).
        layer = self.directory / "revised-no-panels"
        shutil.copytree(self.layer, layer)
        path = layer / "Data/XML/RevisedBuildTray.xml"
        layout = ET.fromstring(path.read_bytes())
        for panels in layout.findall("Queue_Panels"):
            layout.remove(panels)
        path.write_bytes(ET.tostring(layout, encoding="utf-8"))
        data, _ = self.replaced("layers", overflow=True, space=True, layer=layer, mod=self.layered_mod(stock))
        tray = data["build_tray"]
        for now, before in zip(tray["bar_rect"], stock["build_tray"]["bar_rect"]):
            self.assertAlmostEqual(now, before, delta=0.5, msg="the added meshes do not move the bar")
        self.assertGreaterEqual(tray["backdrop"]["back_layers"], SHELL_LAYERS, tray["backdrop"])
        self.assertGreaterEqual(tray["backdrop"]["frame_layers"], SHELL_LAYERS, tray["backdrop"])
        strip = tray["queue_strip"]
        self.assertTrue(strip["active"] and strip["height"] > 0, strip)
        self.assertEqual(strip["art"], "lights", "the strip copies the art under the bar's queue places")
        x, y, width, height = tray["panel_rect"]
        areas = {"tray": (x, y, x + width, y + height), "strip": (x, y - strip["height"], x + width, y)}
        capture = self.directory / "layers.png"
        with Image.open(capture) as image:
            pixels = image.convert("RGB")
        for name, box in areas.items():
            area = pixels.crop(tuple(round(value) for value in box))
            data = [area.getpixel((column, row)) for row in range(area.height) for column in range(area.width)]
            top, covered = (sum(all(abs(value - wanted) < 60 for value, wanted in zip(pixel, colour)) for pixel in data) / len(data)
                            for colour in (TOP_COLOUR, COVERED_COLOUR))
            self.assertGreater(top, 0.1, (name, "the top layer shows between the cards and slots", str(capture)))
            self.assertLess(covered, 0.001, (name, "no layer under it shows", str(capture)))


if __name__ == "__main__":
    unittest.main()
