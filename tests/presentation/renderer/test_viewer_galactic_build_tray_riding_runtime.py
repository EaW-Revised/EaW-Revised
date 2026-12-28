"""GBT-18 and GBT-27 to GBT-29 on the mods that put controls above their bar: what rides on the replacing tray, in a real window.

Three installed workshop mods, each against the same start with the tray switched off: Age of the Clone Wars (its filter
row rides) and Thrawn's Revenge (its filter row stands between the mod's own two queues: it stays in the bar's frame, and
rides only on an opened tray that needs its place), and a Halo mod (its clock buttons,
camera and filters stand on one plate under the queues). Two more only show their unit filters (GCF-02). The positions are read from the controls themselves, and a real click on the moved art must stop there.
Each case skips when the host does not have its mod; no mod file is written.
"""
import json
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET

from tests.presentation.renderer import planet_finder_layer
from tests.presentation.renderer import test_viewer_galactic_command_bar_runtime as support

ROOT, RUNTIME, GAME_ROOT = support.ROOT, support.RUNTIME, support.GAME_ROOT
SIZE = "1920x1080"

DRIVER = '''extends SceneTree
var elapsed = 0.0
var hud_at = -1.0
var step = 0
var done = false
var tab = JSON.parse_string(%(tab)s)
var buy = %(buy)s
var expand = %(expand)s
var names = JSON.parse_string(%(names)s)
var out_path = %(out)s
var out = {"rects": {}, "taken": [], "hovered": ""}
var points = []
var point = -1
var wait = 0
var movie_frames = 0
func _initialize(): call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func move(position):
    var motion = InputEventMouseMotion.new()
    motion.position = position
    motion.global_position = position
    Input.parse_input_event(motion)
func press(position):
    move(position)
    for down in [true, false]:
        var event = InputEventMouseButton.new()
        event.button_index = MOUSE_BUTTON_LEFT
        event.pressed = down
        event.position = position
        event.global_position = position
        Input.parse_input_event(event)
func movie_on():
    # A campaign's opening movie (WST-73) covers the HUD and takes all input: Escape ends it, as for a player.
    for node in root.find_children("*", "CanvasLayer", true, false):
        if node.layer == 1000:
            if movie_frames %% 30 == 0:
                var key = InputEventKey.new()
                key.keycode = KEY_ESCAPE
                key.pressed = true
                Input.parse_input_event(key)
            movie_frames += 1
            return true
    return false
func rect_of(name):
    var node = root.find_child(name, true, false)
    if node == null or not node.is_visible_in_tree(): return null
    var rect = node.get_global_rect()
    return [rect.position.x, rect.position.y, rect.size.x, rect.size.y]
func card_bottom():
    # The planet card's lowest drawn edge: it must stay above its button.
    var card = root.find_child("planet_info_card", true, false)
    if card == null or not card.is_visible_in_tree(): return null
    var bottom = null
    for node in card.find_children("*", "Control", true, false):
        var rect = node.get_global_rect()
        if node.is_visible_in_tree() and rect.size.y > 0 and (bottom == null or rect.end.y > bottom): bottom = rect.end.y
    return bottom
func candidate_points():
    # A grid over the screen above the open tray's bottom: the moved art is wherever the pointer reaches its mask.
    var panel = root.find_child("GalacticBuildTray", true, false)
    if panel == null: return []
    var area = panel.get_global_rect()
    var found = []
    var y = area.position.y - 4.0
    while y > area.position.y - 260.0:
        var x = area.position.x + 4.0
        while x < area.end.x:
            found.append(Vector2(x, y))
            x += 6.0
        y -= 6.0
    return found
func finish():
    done = true
    var file = FileAccess.open(out_path, FileAccess.WRITE)
    file.store_string(JSON.stringify(out))
    file.close()
    root.get_texture().get_image().save_png(out_path.get_basename() + ".png")
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
func _process(delta):
    elapsed += delta
    if done: return false
    if hud_at < 0.0:
        if elapsed > 3.0 and root.find_child("*EawrTacticalHud*", true, false) != null: hud_at = elapsed
        if elapsed > 900.0: finish()
        return false
    if step == 0 and elapsed < 900.0 and movie_on(): hud_at = elapsed
    var since = elapsed - hud_at
    if step == 0 and since > 3.0:
        if tab != null: press(Vector2(tab[0], tab[1]))
        move(Vector2(1900, 600))
        step = 1
    elif step == 1 and since > 4.5 and (buy or expand):
        # The tray's first card (one more unit in the queue), and its handle.
        var node = root.find_child("build_tray_entry" if buy else "GalacticBuildTrayHandle", true, false)
        if buy: buy = false
        else: expand = false
        if node != null and node.is_visible_in_tree(): press(node.get_global_rect().get_center())
        move(Vector2(1900, 600))
    elif step == 1 and since > 7.0:
        for name in names: out["rects"][name] = rect_of(name)
        out["card_bottom"] = card_bottom()
        points = candidate_points()
        step = 2
    elif step == 2:
        # One point a frame: move there, and on the next frame ask what the pointer is over.
        if point >= 0:
            var control = root.gui_get_hovered_control()
            if control != null and "GalacticBuildTrayRiding" in str(control.get_path()) and control.get_class() == "EawrUiHitMask":
                out["taken"] = [points[point].x, points[point].y]
                out["hovered"] = str(control.get_path())
                press(points[point])
                step = 3
                wait = 30
                return false
        point += 1
        if point >= points.size():
            finish()
            return false
        move(points[point])
    elif step == 3:
        wait -= 1
        if wait <= 0: finish()
    return false
'''


def centre(rect):
    return [rect[0] + rect[2] / 2, rect[1] + rect[3] / 2]


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires the GPU viewer and installed FoC")
class GalacticBuildTrayRidingRuntime(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-tray-riding-"))
        cls.layer = cls.directory / "revised"
        xml = cls.layer / "Data/XML"
        xml.mkdir(parents=True)
        for name in ("RevisedBuildTray.xml", "RevisedBuildTrayGroups.xml"):
            shutil.copyfile(ROOT / "tools/revised_build_tray" / name, xml / name)
        shutil.copyfile(ROOT / "tools/revised_planet_search/RevisedPlanetSearch.xml", xml / "RevisedPlanetSearch.xml")
        planet_finder_layer.install_art(cls.layer)

    def mod_folder(self, item):
        if checked := os.environ.get("EAWR_MOD_ROOT_" + item):  # the copy the GPU host names for this mod
            return pathlib.Path(checked)
        bases = [pathlib.Path(GAME_ROOT).parents[1] / "workshop/content/32470"]
        if os.environ.get("EAWR_REMAKE_MOD_ROOT"):
            bases.insert(0, pathlib.Path(os.environ["EAWR_REMAKE_MOD_ROOT"]).parent)
        for base in bases:
            if (base / item).is_dir():
                return base / item
        self.skipTest("workshop mod %s is not installed" % item)

    def staged_start(self, name, mod, campaign, tech, faction, planet, structures):
        """A copy of the campaign's file with money, tech and `structures` at `planet`, in its own layer."""
        needle = re.compile(rb'Name\s*=\s*"' + re.escape(campaign.encode()) + rb'"', re.I)
        data_folder = next(mod / part for part in ("Data", "DATA", "data") if (mod / part).is_dir())
        source = next(path for path in data_folder.rglob("*") if path.suffix.lower() == ".xml" and path.is_file()
                      and path.stat().st_size < 8_000_000 and needle.search(path.read_bytes()))
        layer = self.directory / ("start-" + name)
        target = layer / source.relative_to(mod)
        target.parent.mkdir(parents=True, exist_ok=True)
        tree = ET.fromstring(source.read_bytes().lstrip())
        node = next(item for item in tree if (item.get("Name") or "").lower() == campaign.lower())
        for child in node:
            text = (child.text or "").strip()
            if child.tag == "Starting_Credits" and "," in text:
                child.text = text.split(",")[0] + ", 400000"
            elif tech and child.tag == "Starting_Tech_Level" and "," in text:
                child.text = text.split(",")[0] + ", %d" % tech
        for structure in structures:
            ET.SubElement(node, "Starting_Forces").text = "%s, %s, %s" % (faction, planet, structure)
        target.write_bytes(ET.tostring(tree, encoding="utf-8"))
        return layer

    def launch(self, name, campaign, roots, *, switch=None, tab=None, names=(), focus=None, buy=False, expand=False,
               queue=None):
        lines = ["eawr-settings 1", "revised_layer_enabled=1", "revised_layer_path=" + self.layer.as_posix()]
        if switch is not None:
            lines += ["gameplay.galactic_build_tray=%d" % switch, "migrate.build_tray_choices=1"]
        settings = self.directory / (name + ".cfg")
        settings.write_text("\n".join(lines) + "\n", encoding="utf-8")
        report, out, driver = (self.directory / (name + suffix) for suffix in (".json", "-driver.json", ".gd"))
        driver.write_text(DRIVER % {"tab": repr(json.dumps(tab)), "buy": str(buy).lower(), "expand": str(expand).lower(), "names": repr(json.dumps(list(names))),
                                    "out": json.dumps(out.as_posix())}, encoding="utf-8")
        arguments = ["--eawr-galactic", campaign, "--eawr-game-root", GAME_ROOT, "--eawr-galactic-paused", "yes",
                     "--eawr-galactic-dismiss-story", "yes", "--eawr-galactic-ai", "off", "--eawr-settings-file", str(settings),
                     "--eawr-report", str(report), "--eawr-environment", "map", "--eawr-lighting", "sh",
                     "--eawr-shadows", "on", "--eawr-audio", "off", "--eawr-mod-root", ";".join(str(r) for r in roots)]
        if focus:
            arguments += ["--eawr-galactic-focus", str(focus), "--eawr-galactic-flight-ms", "750"]
        if queue:  # the ordinary purchase order, before the mod's story can lock the controls
            arguments += ["--eawr-galactic-queue", queue, "--eawr-galactic-queue-planet", str(focus)]
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", SIZE, "--path",
                                 str(ROOT / "apps/viewer/project"), "--script", str(driver), "--", *arguments],
                                cwd=ROOT, capture_output=True, text=True, timeout=1200, check=False)
        log = result.stdout + result.stderr
        (self.directory / (name + ".log")).write_text(log, encoding="utf-8")
        self.assertTrue(report.is_file(), log)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(result.returncode, 0, data.get("failure") or log)
        seen = json.loads(out.read_text(encoding="utf-8")) if out.is_file() else {}
        return data, seen

    def pair(self, name, item, campaign, tech, faction, planet, structures, tab, names, **steps):
        mod = self.mod_folder(item)
        roots = [self.staged_start(name, mod, campaign, tech, faction, planet, structures), mod]
        galaxy, _ = self.launch(name + "-galaxy", campaign, roots)
        planet_id = next(p["id"] for p in galaxy["planets"] if p["name"].lower() == planet.lower())
        tab_name = {"space": "b_space_tab", "ground": "b_planet_tab"}[tab]
        point = next(centre(c["hit_rect"]) for c in galaxy["command_bar"]["controls"]
                     if c["name"] == tab_name and c.get("hit_rect"))
        wanted = list(names) + ["planet_info"]
        off, bar = self.launch(name + "-off", campaign, roots, switch=0, tab=point, names=wanted, focus=planet_id)
        data, tray = self.launch(name + "-replace", campaign, roots, tab=point, names=wanted, focus=planet_id, **steps)
        report = data["build_tray"]
        self.assertTrue(report["replacing"], report)
        return off, bar, data, tray, report

    def assert_row_rode(self, names, bar, tray, report):
        moved = 0
        for name in names:
            before, after = bar["rects"].get(name), tray["rects"].get(name)
            if before is None or after is None:
                continue
            self.assertLess(after[1], before[1] - 5.0, (name, "rides up", before, after))
            self.assertAlmostEqual(after[1] - before[1], report["riding_dy"], delta=1.0, msg=name)
            self.assertAlmostEqual(after[0], before[0], delta=0.5, msg=name)
            moved += 1
        self.assertGreater(moved, 0, (names, bar["rects"], tray["rects"]))
        self.assertTrue(report["riding_art"], "the art under the row moved too")

    def assert_row_in_its_frame(self, report):
        self.assertGreater(report["queue_gap"], 0.0, "the strip leaves the row free, as the mod's own queues do")
        self.assertEqual((report["riding"], report["riding_dy"], report["riding_art"]), ([], 0, []), "the row stays")
        self.assertEqual(report["art_holes"], 0, "nothing of the mod's frame is left out")

    def assert_art_takes_the_click(self, off, data, tray):
        self.assertTrue(tray["taken"], "the pointer reaches the moved art somewhere above the tray")
        self.assertEqual(data["map_input"]["selected"], off["map_input"]["selected"], "the click changed the selection")
        self.assertEqual(data["ground_hud"]["clicks"], off["ground_hud"]["clicks"], "the click went through")
        self.assertEqual(data["live_session"]["submitted_orders"], off["live_session"]["submitted_orders"])
        for key in ("eye", "target"):
            for now, before in zip(data["camera"][key], off["camera"][key]):
                self.assertAlmostEqual(now, before, places=3, msg=("the camera moved", key))

    def test_the_clone_wars_filter_row_rides_and_its_art_takes_the_click(self):
        names = ["b_filters0", "b_filters1", "Filter_1", "Filter_8"]
        structures = ["E_Shipyard_FighterModule", "E_Shipyard_FrigateModule", "Rep_Barracks_Level_3",
                      "Rep_Ground_Light_Vehicle_Factory", "Rep_Ground_Heavy_Vehicle_Factory", "Jedi_Academy"]
        off, bar, data, tray, report = self.pair("aotcw", "3387971722", "Story_Awakening_of_the_Clone_Wars_Republic", 5,
                                                 "Empire", "Coruscant", structures, "ground", names)
        self.assert_row_rode(names, bar, tray, report)
        self.assert_art_takes_the_click(off, data, tray)

    def test_the_thrawn_tray_stays_when_no_planet_is_selected(self):
        """GBT-27 (owner, 2026-12-23): with nothing selected the mod's bar keeps the tray, empty, and its filter row on it."""
        data, _ = self.launch("tr-none", "Thrawn_Rebel", [self.mod_folder("1125571106")], tab=[-10000, -10000])
        self.assertEqual(data["map_input"]["selected"], 0, "a click that hits nothing clears the selection")
        report = data["build_tray"]
        self.assertTrue(report["replacing"], ("the mod's own bar came back", report))
        self.assertEqual((report["handle"], report["shown_entries"]), (False, []), report)
        self.assertAlmostEqual(report["panel_rect"][2], report["normal_width"], delta=0.5, msg=report)
        self.assert_row_in_its_frame(report)
        self.assertAlmostEqual(report["panel_rect"][1], report["bar_rect"][1], delta=0.5, msg="as tall as the slots' box (GBT-28)")
        self.assertGreater(report["bar_rect"][2], 0.0, "the slots' box is read after the bar has placed them")
        log = (self.directory / "tr-none.log").read_text(encoding="utf-8")
        self.assertNotIn("the bar has no shell art", log, "nothing is laid out before that")

    THRAWN_ROW = ("b_ground_filter", "b_space_filter01", "b_space_filter02", "b_space_filter03", "b_space_filter04")

    def test_the_thrawn_filter_row_stays_in_the_frame_beside_the_queue(self):
        """GBT-28: a planet with one row of choices and a unit in the queue. The row is where the mod's bar has it."""
        _, bar, _, tray, report = self.pair("tr-row", "1125571106", "Thrawn_Rebel", None, "Rebel", "Aargau", [], "ground",
                                            self.THRAWN_ROW, buy=True)
        self.assert_row_in_its_frame(report)
        for name in self.THRAWN_ROW:
            self.assertIsNotNone(bar["rects"][name], (name, "shows in the mod's bar"))
            for now, was in zip(tray["rects"][name], bar["rects"][name]):
                self.assertAlmostEqual(now, was, delta=0.5, msg=(name, tray["rects"][name], bar["rects"][name]))
        slots = report["queue_strip"]["slots"]
        self.assertTrue(slots, "the bought unit stands in the strip")
        row = [tray["rects"][name] for name in self.THRAWN_ROW]
        left, right = min(r[0] for r in row), max(r[0] + r[2] for r in row)
        for slot in slots:
            x, _, width, _ = slot["rect"]
            self.assertTrue(x + width <= left or x >= right, (slot, left, right))

    def test_the_thrawn_filter_row_rides_on_an_opened_tray_with_no_gap_under_it(self):
        """GBT-28: a tray taller than the slots' box needs the row's place. The row goes up only as far as the tray and its
        handle reach, and the tray's back fills what is left between them."""
        off, bar, data, tray, report = self.pair("tr", "1125571106", "Thrawn_Rebel", None, "Rebel", "Coruscant", [],
                                                 "ground", self.THRAWN_ROW, expand=True)
        self.assertTrue(report["open"], report)
        self.assertLess(report["panel_rect"][1], report["bar_rect"][1] - 20.0, ("the staged planet fills two rows", report))
        self.assert_row_rode(self.THRAWN_ROW, bar, tray, report)
        band, joint, panel = report["riding_art"][-1], report["joint_rect"], report["panel_rect"]
        self.assertLessEqual(band[1] + band[3] - report["handle_rect"][1], 6.5,
                             "the handle reaches only into the art around the row's buttons (4 units), not onto them")
        self.assertAlmostEqual(joint[1], band[1] + band[3], delta=0.5, msg="from the row")
        self.assertAlmostEqual(joint[1] + joint[3], panel[1], delta=0.5, msg="down to the tray")
        self.assertEqual((joint[0], joint[2]), (band[0], band[2]), "as wide as the row's art")
        self.assertLessEqual(joint[3], report["handle_rect"][3], "no higher than the handle: no room is kept for the strip")
        before, after = bar["rects"]["planet_info"], tray["rects"]["planet_info"]
        self.assertAlmostEqual(before[1] - after[1], report["planet_info_lift"], delta=1.0, msg="the button itself moved")
        self.assertIsNotNone(tray["card_bottom"], "the planet card shows")
        self.assertLessEqual(tray["card_bottom"], after[1] + 1.0, "and does not cover the button")
        self.assertTrue(after[1] + after[3] <= panel[1] or after[0] >= panel[0] + panel[2], (after, panel))
        self.assert_art_takes_the_click(off, data, tray)

    HALO, HALO_START = "3460641869", "Sandbox_Halo_Evolved_UNSC"
    HALO_CLOCK = ("b_play_pause", "b_fast_forward", "b_droid_help")
    HALO_ROW = ("b_play_pause", "b_fast_forward", "b_camera_g", "b_filters0", "b_filters7")

    def assert_clock_icons(self, data):
        """GCF-02: the mod gives these buttons a 1 x 1 blank; the icon keeps its own 36 x 37 size over the click area."""
        controls = {row["name"]: row for row in data["command_bar"]["controls"]}
        scale = data["build_tray"]["full_width"] / 699.0  # the mod's slot box, reference units
        for name in self.HALO_CLOCK:
            icon, hit = controls[name]["icon_rect"], controls[name]["hit_rect"]
            self.assertTrue(controls[name]["visible"], name)
            self.assertAlmostEqual(icon[2], 36 * scale, delta=1.0, msg=(name, icon))
            self.assertAlmostEqual(icon[3], 37 * scale, delta=1.0, msg=(name, icon))
            if name != "b_droid_help":  # its mesh is not centred on its bone
                for now, wanted in zip(centre(icon), centre(hit)):
                    self.assertAlmostEqual(now, wanted, delta=2.0, msg=(name, icon, hit))

    def assert_paused_look(self, data):
        """GCF-02: the lit pause button's selected art, and its flash (which is that art), keep that art's own 36 x 37 size."""
        pause = next(row for row in data["command_bar"]["controls"] if row["name"] == "b_play_pause")
        scale = data["build_tray"]["full_width"] / 699.0
        self.assertEqual(pause["state"], "selected", pause)
        for layer in ("state_rect", "flash_rect"):
            for now, wanted in zip(pause[layer][2:] + centre(pause[layer]), [36 * scale, 37 * scale] + centre(pause["icon_rect"])):
                self.assertAlmostEqual(now, wanted, delta=1.0, msg=(layer, pause))

    def test_the_halo_row_stays_in_the_frame_under_the_queue(self):
        """GBT-29: on another player's planet (nothing to build, the owner's picture) the mod's plate is where its bar has
        it, once, and in one piece."""
        roots = [self.mod_folder(self.HALO)]
        start, _ = self.launch("halo-start", self.HALO_START, roots)  # the mod starts with the home planet selected
        foreign = next(p["id"] for p in start["planets"] if p["name"].lower() == "sanghelios")
        data, _ = self.launch("halo-foreign", self.HALO_START, roots, focus=foreign)
        self.assertEqual(data["build_tray"]["shown_entries"], [], "nothing to build there")
        self.assert_clock_icons(data)
        self.assert_paused_look(data)
        report = data["build_tray"]
        self.assertTrue(report["replacing"] and report["row_under_queues"], report)
        self.assertEqual((report["riding"], report["riding_dy"], report["riding_art"]), ([], 0, []), "the row stays")
        self.assertEqual(report["art_holes"], 0, "nothing of the mod's frame is left out")
        self.assertAlmostEqual(report["panel_rect"][1], report["bar_rect"][1], delta=0.5, msg="as tall as the slots' box")
        self.assertEqual(report["queue_strip"]["art"], "none", "the buttons' plate is not copied as queue lights")

    def test_the_halo_plate_rides_whole_with_the_button_beside_the_tray(self):
        """GBT-29: a planet with build choices and a building in the queue. Whatever the tray and its handle need, the row and
        its plate move as one, and the queue stands on that plate."""
        _, bar, data, tray, report = self.pair("halo", self.HALO, self.HALO_START, None, "Rebel", "Earth", [], "ground",
                                               self.HALO_ROW, queue="R_Ground_Barracks")
        self.assert_clock_icons(data)
        self.assertTrue(report["row_under_queues"], report)
        for name in self.HALO_ROW:
            self.assertAlmostEqual(tray["rects"][name][1] - bar["rects"][name][1], report["riding_dy"], delta=1.0, msg=name)
            self.assertAlmostEqual(tray["rects"][name][0], bar["rects"][name][0], delta=0.5, msg=name)
        self.assertLess(report["riding_dy"], 0.0, "the handle needs room under the row")
        band, panel, joint = report["riding_art"][0], report["panel_rect"], report["joint_rect"]
        self.assertLess(band[0], panel[0] - 40.0, "the plate's left end came too")
        self.assertGreater(band[0] + band[2], panel[0] + panel[2] + 40.0, "and its right end")
        self.assertAlmostEqual(report["strip_height"], panel[1] - band[1] + report["queue_strip"]["height"], delta=1.0,
                               msg="the strip stands on the plate's top edge")
        self.assertEqual(len(data["production_queues"]), 1, data["production_queues"])
        slots = report["queue_strip"]["slots"]
        self.assertEqual(len(slots), 1, "the queued building stands in the strip")
        x, y, width, height = slots[0]["rect"]
        self.assertGreater(height, 20.0, slots)
        self.assertLessEqual(y + height, band[1] + 0.5, ("on the plate, not over its buttons", slots, band))
        self.assertGreaterEqual(y, band[1] - report["queue_strip"]["height"] - 0.5, ("and not above the strip", slots, band))
        self.assertTrue(panel[0] <= x and x + width <= panel[0] + panel[2], (slots, panel))
        self.assertAlmostEqual(joint[1], band[1] + band[3], delta=0.5, msg="the tray's back goes up to the plate")
        self.assertAlmostEqual(joint[1] + joint[3], panel[1], delta=0.5, msg="from the tray")
        self.assertEqual(report["queue_strip"]["art"], "none", "the buttons' plate is not copied as queue lights")

    def assert_filters_keep_their_layers(self, name, item, campaign, filters):
        """GCF-02 on a mod whose unit filters have a 36 x 35 blank under a 35 x 35 icon; its bar has no row under its queues."""
        data, _ = self.launch(name, campaign, [self.mod_folder(item)], tab=[-10000, -10000])
        report = data["build_tray"]
        self.assertTrue(report["replacing"], report)
        self.assertFalse(report["row_under_queues"], report)
        controls = {row["name"].lower(): row for row in data["command_bar"]["controls"]}
        for wanted in filters:
            row = controls[wanted.lower()]
            scale = row["rect"][2] / 36.0
            self.assertAlmostEqual(row["rect"][3], 35 * scale, delta=0.1, msg=row)
            for now in row["icon_rect"][2:]:
                self.assertAlmostEqual(now, 35 * scale, delta=0.1, msg=("not stretched to the blank", row))
            for now, middle in zip(centre(row["icon_rect"]), centre(row["rect"])):
                self.assertAlmostEqual(now, middle, delta=0.1, msg=row)

    def test_filters_named_like_production_cards_are_filters(self):
        self.assert_filters_keep_their_layers("card-names", "2712013423", "Sandbox_Equal_Footing_Rebel",
                                              ["b_Create_%d" % number for number in range(26, 34)])

    def test_the_awakening_filters_and_bar_stay_as_they_are(self):
        self.assert_filters_keep_their_layers("aotr", "1397421866", "Sandbox_Random_Starts_North_Worlds_Rebel",
                                              ["Filter_%d" % number for number in range(1, 9)])


if __name__ == "__main__":
    unittest.main()
