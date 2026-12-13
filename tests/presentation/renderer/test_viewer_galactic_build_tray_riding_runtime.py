"""GBT-18 on the mods that put controls above their bar: what rides on the replacing tray, in a real window.

Two installed workshop mods, each against the same start with the tray switched off: Age of the Clone Wars (its filter
row rides) and Thrawn's Revenge (its filter row rides with its plate's ends, and the tray reaches the planet info
button). The positions are read from the controls themselves, and a real click on the moved art must stop there.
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
var names = JSON.parse_string(%(names)s)
var out_path = %(out)s
var out = {"rects": {}, "taken": [], "hovered": ""}
var points = []
var point = -1
var wait = 0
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
    var since = elapsed - hud_at
    if step == 0 and since > 3.0:
        if tab != null: press(Vector2(tab[0], tab[1]))
        move(Vector2(1900, 600))
        step = 1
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

    def launch(self, name, campaign, roots, *, switch=None, tab=None, names=(), focus=None):
        lines = ["eawr-settings 1", "revised_layer_enabled=1", "revised_layer_path=" + self.layer.as_posix()]
        if switch is not None:
            lines += ["gameplay.galactic_build_tray=%d" % switch, "migrate.build_tray_choices=1"]
        settings = self.directory / (name + ".cfg")
        settings.write_text("\n".join(lines) + "\n", encoding="utf-8")
        report, out, driver = (self.directory / (name + suffix) for suffix in (".json", "-driver.json", ".gd"))
        driver.write_text(DRIVER % {"tab": repr(json.dumps(tab)), "names": repr(json.dumps(list(names))),
                                    "out": json.dumps(out.as_posix())}, encoding="utf-8")
        arguments = ["--eawr-galactic", campaign, "--eawr-game-root", GAME_ROOT, "--eawr-galactic-paused", "yes",
                     "--eawr-galactic-dismiss-story", "yes", "--eawr-galactic-ai", "off", "--eawr-settings-file", str(settings),
                     "--eawr-report", str(report), "--eawr-environment", "map", "--eawr-lighting", "sh",
                     "--eawr-shadows", "on", "--eawr-audio", "off", "--eawr-mod-root", ";".join(str(r) for r in roots)]
        if focus:
            arguments += ["--eawr-galactic-focus", str(focus), "--eawr-galactic-flight-ms", "750"]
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

    def pair(self, name, item, campaign, tech, faction, planet, structures, tab, names):
        mod = self.mod_folder(item)
        roots = [self.staged_start(name, mod, campaign, tech, faction, planet, structures), mod]
        galaxy, _ = self.launch(name + "-galaxy", campaign, roots)
        planet_id = next(p["id"] for p in galaxy["planets"] if p["name"].lower() == planet.lower())
        tab_name = {"space": "b_space_tab", "ground": "b_planet_tab"}[tab]
        point = next(centre(c["hit_rect"]) for c in galaxy["command_bar"]["controls"]
                     if c["name"] == tab_name and c.get("hit_rect"))
        wanted = list(names) + ["planet_info"]
        off, bar = self.launch(name + "-off", campaign, roots, switch=0, tab=point, names=wanted, focus=planet_id)
        data, tray = self.launch(name + "-replace", campaign, roots, tab=point, names=wanted, focus=planet_id)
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

    def test_the_thrawn_filter_row_and_the_planet_info_button_move_up(self):
        names = ["b_space_filter01", "b_space_filter04", "b_ground_filter"]
        off, bar, data, tray, report = self.pair("tr", "1125571106", "Thrawn_Rebel", None, "Rebel", "Coruscant", [],
                                                 "ground", names)
        self.assert_row_rode(names, bar, tray, report)
        before, after = bar["rects"]["planet_info"], tray["rects"]["planet_info"]
        self.assertGreater(report["planet_info_lift"], 0.0, report)
        self.assertAlmostEqual(before[1] - after[1], report["planet_info_lift"], delta=1.0, msg="the button itself moved")
        self.assertIsNotNone(tray["card_bottom"], "the planet card shows")
        self.assertLessEqual(tray["card_bottom"], after[1] + 1.0, "and does not cover the lifted button")
        panel = report["panel_rect"]
        self.assertTrue(after[1] + after[3] <= panel[1] or after[0] >= panel[0] + panel[2], (after, panel))
        self.assert_art_takes_the_click(off, data, tray)


if __name__ == "__main__":
    unittest.main()
