"""GFDH-04 (#8553, #9019): the ground-slot highlight on a real galaxy with spaced planets, with real viewport input.

Rig-only eye check: a real sandbox campaign (not the synthetic overlapping scene of the ground-stack runtime test, #9018). The
driver presses a visible ground stack, drags it over the map, and saves four pictures: idle, stack held, stack held over a
slot, stack released. The report's ground_slots rows give the count of shown slots.
"""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET

try:
    from . import test_viewer_planet_hud_runtime as support
except ImportError:
    import test_viewer_planet_hud_runtime as support

CAMPAIGN_FILE = "campaigns_underworld_gc.xml"

DRIVER = '''extends SceneTree
var frame = 0
var viewport: SubViewport
var directory = %(directory)s
var source = Vector2.ZERO
var slot_point = Vector2.ZERO
var planet = ""
var rows = []
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    viewport = SubViewport.new()
    viewport.size = Vector2i(1280, 720)
    viewport.handle_input_locally = true
    viewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS
    root.add_child(viewport)
    viewport.add_child(instance)
    viewport.notify_mouse_entered()
    current_scene = viewport
func motion(point, held):
    var event = InputEventMouseMotion.new()
    event.position = point
    event.global_position = point
    event.relative = Vector2(8, 0)
    event.button_mask = MOUSE_BUTTON_MASK_LEFT if held else 0
    viewport.push_input(event, true)
func mouse(point, down):
    var event = InputEventMouseButton.new()
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = down
    event.position = point
    event.global_position = point
    viewport.push_input(event, true)
func shot(label):
    viewport.get_texture().get_image().save_png(directory + "/" + label + ".png")
func visible_slots():
    var found = []
    for node in viewport.find_children("ground_presence_*", "TextureButton", true, false):
        if node.is_visible_in_tree() and node.self_modulate.a8 == 128:
            found.append(str(node.name))
    return found
func note(tag):
    var row = {"tag": tag, "frame": frame, "dragging": viewport.gui_is_dragging(), "slots": visible_slots()}
    rows.append(row)
    print("EYE_ROW=", JSON.stringify(row))
func finish(why):
    print("EYE_END=", why)
    var file = FileAccess.open(directory + "/rows.json", FileAccess.WRITE)
    file.store_string(JSON.stringify(rows))
    file.close()
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
func _process(_delta):
    frame += 1
    if frame == 400:
        var candidates = []
        for node in viewport.find_children("ground_presence_*", "", true, false):
            if node.is_visible_in_tree():
                var rect = node.get_global_rect()
                candidates.append([str(node.name), rect.get_center()])
        print("EYE_CANDIDATES=", JSON.stringify(candidates))
        if candidates.is_empty():
            finish("no-ground-stack")
            return true
        planet = candidates[0][0]
        source = candidates[0][1]
        note("idle")
        shot("1-idle")
    elif frame == 420:
        motion(source, false)
    elif frame == 424:
        mouse(source, true)
    elif frame >= 428 and frame < 440:
        motion(source + Vector2(4 * (frame - 427), 0), true)
    elif frame == 450:
        note("held")
        shot("2-held")
        var slots = viewport.find_children("ground_presence_*", "TextureButton", true, false)
        for node in slots:
            if node.is_visible_in_tree() and node.self_modulate.a8 == 128:
                slot_point = node.get_global_rect().get_center()
                break
        if slot_point == Vector2.ZERO:
            finish("no-slot-while-held")
            return true
    elif frame >= 452 and frame < 464:
        motion(source.lerp(slot_point, float(frame - 451) / 12.0), true)
    elif frame == 480:
        note("hover-slot")
        shot("3-hover-slot")
    elif frame == 484:
        mouse(slot_point, false)
    elif frame == 520:
        note("released")
        shot("4-released")
        finish("done")
    return false
'''


ORBIT_DRIVER = '''extends SceneTree
var frame = 0
var viewport: SubViewport
var directory = %(directory)s
var source = Vector2.ZERO
var slot_point = Vector2.ZERO
var planet = ""
var rows = []
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    viewport = SubViewport.new()
    viewport.size = Vector2i(1280, 720)
    viewport.handle_input_locally = true
    viewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS
    root.add_child(viewport)
    viewport.add_child(instance)
    viewport.notify_mouse_entered()
    current_scene = viewport
func motion(point, held):
    var event = InputEventMouseMotion.new()
    event.position = point
    event.global_position = point
    event.relative = Vector2(8, 0)
    event.button_mask = MOUSE_BUTTON_MASK_LEFT if held else 0
    viewport.push_input(event, true)
func mouse(point, down):
    var event = InputEventMouseButton.new()
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = down
    event.position = point
    event.global_position = point
    viewport.push_input(event, true)
func shot(label):
    viewport.get_texture().get_image().save_png(directory + "/" + label + ".png")
func visible_slots():
    var found = []
    for node in viewport.find_children("ground_presence_*", "TextureButton", true, false):
        if node.is_visible_in_tree() and node.self_modulate.a8 == 128:
            found.append(str(node.name))
    return found
func note(tag):
    var row = {"tag": tag, "frame": frame, "dragging": viewport.gui_is_dragging(), "slots": visible_slots()}
    rows.append(row)
    print("EYE_ROW=", JSON.stringify(row))
func finish(why):
    print("EYE_END=", why)
    var file = FileAccess.open(directory + "/rows.json", FileAccess.WRITE)
    file.store_string(JSON.stringify(rows))
    file.close()
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
func _process(_delta):
    frame += 1
    if frame == 400:
        for node in viewport.find_children("ground_presence_*", "TextureButton", true, false):
            if node.is_visible_in_tree():
                planet = str(node.name).trim_prefix("ground_presence_")
                source = node.get_global_rect().get_center()
                break
        if planet == "":
            finish("no-ground-stack")
            return true
    elif frame == 420: motion(source, false)
    elif frame == 424: mouse(source, true)
    elif frame >= 428 and frame < 440: motion(source + Vector2(4 * (frame - 427), 0), true)
    elif frame == 450:
        own_point = orbit_slot(true)
        other_point = orbit_slot(false)
        if own_point == Vector2.ZERO or other_point == Vector2.ZERO:
            finish("no-orbit-slot-while-held")
            return true
        motion(own_point, true)
    elif frame == 456: motion(own_point + Vector2(1, 0), true)
    elif frame == 468: highlight("own")
    elif frame == 470: motion(other_point, true)
    elif frame == 476: motion(other_point + Vector2(1, 0), true)
    elif frame == 488: highlight("other")
    elif frame == 490: mouse(other_point, false)
    elif frame == 520: finish("done")
    return false
var own_point = Vector2.ZERO
var other_point = Vector2.ZERO
# The target on the stack's own planet is one of its fleet icons or empty slots (the hovered planet's receivers are
# fleet_empty_slot_*); the other planet's is the nearest empty slot copy, fleet_reach_slot_<planet>_*.
func orbit_slot(own):
    if own:
        for pattern in ["fleet_presence_" + planet + "_*", "fleet_reach_slot_" + planet + "_*", "fleet_empty_slot_*"]:
            for node in viewport.find_children(pattern, "TextureButton", true, false):
                if node.is_visible_in_tree(): return node.get_global_rect().get_center()
        return Vector2.ZERO
    var best = Vector2.ZERO
    for node in viewport.find_children("fleet_reach_slot_*", "TextureButton", true, false):
        var point = node.get_global_rect().get_center()
        if not node.is_visible_in_tree() or str(node.name).begins_with("fleet_reach_slot_" + planet + "_"): continue
        if not Rect2(40, 0, 1200, 500).has_point(point): continue
        if best == Vector2.ZERO or point.distance_to(source) < best.distance_to(source): best = point
    return best
func highlight(tag):
    var quad = viewport.find_child("fleet_drag_highlight", true, false)
    rows.append({"tag": tag, "highlight": quad != null and quad.is_visible_in_tree(), "planet": planet})
    shot(tag)
'''


REMAKE_DRIVER = '''extends SceneTree
var frame = 0
var viewport: SubViewport
var directory = %(directory)s
var source = Vector2.ZERO
var rows = []
var targets = [["corulag", 37], ["carida", 31], ["brentaal", 96], ["aargau", 75], ["teta", 50]]
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    viewport = SubViewport.new()
    viewport.size = Vector2i(1280, 720)
    viewport.handle_input_locally = true
    viewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS
    root.add_child(viewport)
    viewport.add_child(instance)
    viewport.notify_mouse_entered()
    current_scene = viewport
func motion(point, held):
    var event = InputEventMouseMotion.new()
    event.position = point
    event.global_position = point
    event.relative = Vector2(8, 0)
    event.button_mask = MOUSE_BUTTON_MASK_LEFT if held else 0
    viewport.push_input(event, true)
func mouse(point, down):
    var event = InputEventMouseButton.new()
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = down
    event.position = point
    event.global_position = point
    viewport.push_input(event, true)
func note(tag):
    var slots = []
    for node in viewport.find_children("ground_presence_*", "TextureButton", true, false):
        if node.is_visible_in_tree():
            slots.append({"name": str(node.name), "alpha": node.self_modulate.a8, "rect": [node.get_global_rect().position.x, node.get_global_rect().position.y, node.size.x, node.size.y]})
    var highlight = viewport.find_child("fleet_drag_highlight", true, false)
    rows.append({"tag": tag, "dragging": viewport.gui_is_dragging(), "slots": slots,
        "highlight": str(highlight.get_parent().name) if highlight and highlight.is_visible_in_tree() else ""})
    viewport.get_texture().get_image().save_png(directory + "/" + tag + ".png")
func target_point(id):
    var ground = viewport.find_child("ground_presence_" + str(id), true, false)
    if ground and ground.is_visible_in_tree(): return ground.get_global_rect().get_center()
    var name = viewport.find_child("planet_name_" + str(id), true, false)
    assert(name != null and name.is_visible_in_tree())
    # The Remake component's text offset is 0,-15 reference units; the HUD uses a 720/768 scale.
    return name.get_global_rect().get_center() - Vector2(0, 15.0 * 720.0 / 768.0)
func _process(_delta):
    frame += 1
    if frame == 400:
        var ground = viewport.find_child("ground_presence_35", true, false)
        assert(ground != null and ground.is_visible_in_tree())
        source = ground.get_global_rect().get_center()
        viewport.get_texture().get_image().save_png(directory + "/idle.png")
    elif frame == 420: motion(source, false)
    elif frame == 424: mouse(source, true)
    elif frame >= 428 and frame < 440: motion(source + Vector2(4 * (frame - 427), 0), true)
    elif frame == 460: note("held-away")
    elif frame >= 480 and frame < 680:
        var index = int((frame - 480) / 40)
        var phase = (frame - 480) %% 40
        if phase == 0: motion(target_point(targets[index][1]), true)
        elif phase == 30: note(targets[index][0])
    elif frame == 700:
        var file = FileAccess.open(directory + "/rows.json", FileAccess.WRITE)
        file.store_string(JSON.stringify(rows))
        file.close()
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
'''


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticGroundSlotsEye(unittest.TestCase):
    def test_remake_grand_ground_hover_eye(self):
        """Keep the same Grand campaign and source as the retail observations for visual comparison."""
        self._remake_grand_ground_hover_eye(False)

    def test_remake_staged_ground_hover_eye(self):
        """Stage full, neutral and allied planets for comparison with the retail debug captures."""
        self._remake_grand_ground_hover_eye(True)

    def _remake_grand_ground_hover_eye(self, staged):
        remake = os.environ.get("EAWR_REMAKE_MOD_ROOT")
        if not remake:
            self.skipTest("requires the Remake stack")
        base = pathlib.Path(remake)
        chain = [base.parent / "3229239424", base.parent / "2794270450", base]
        if not all(path.is_dir() for path in chain):
            self.skipTest("requires French Fried Taters, Holdouts and Remake")
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-remake-ground-eye-"))
        if staged:
            campaign_file = "Campaigns_Imperial_Web_Way_4Grand.xml"
            source = next((path / "Data" / "XML" / campaign_file for path in chain
                           if (path / "Data" / "XML" / campaign_file).is_file()), None)
            self.assertIsNotNone(source, "Grand campaign XML must be loose in the Remake chain")
            tree = ET.parse(source)
            campaign = next((node for node in tree.getroot() if node.get("Name") == "GC_Full_Web_Way_Imperial"), None)
            self.assertIsNotNone(campaign, "%s has no campaign GC_Full_Web_Way_Imperial" % campaign_file)
            for row in list(campaign.findall("Starting_Forces")):
                if len(row.text.split(",")) >= 2 and row.text.split(",")[1].strip().lower() == "aargau_ww":
                    campaign.remove(row)
            for _ in range(3):
                ET.SubElement(campaign, "Starting_Forces").text = "Empire, Corulag_WW, Trooper_Walker_Regiment"
            overlay = directory / "staged-mod"
            xml = overlay / "Data" / "XML"
            xml.mkdir(parents=True)
            tree.write(xml / campaign_file, encoding="utf-8", xml_declaration=True)
            faction_file = "FACTIONS.XML"
            faction_source = next((path / "Data" / "XML" / faction_file for path in chain
                                   if (path / "Data" / "XML" / faction_file).is_file()), None)
            self.assertIsNotNone(faction_source, faction_file)
            factions = ET.parse(faction_source)
            for faction_name, ally in [("Empire", "Republic"), ("Republic", "Empire")]:
                faction = next((node for node in factions.getroot() if node.get("Name") == faction_name), None)
                self.assertIsNotNone(faction, "%s has no faction %s" % (faction_file, faction_name))
                enemies = faction.find("Enemies")
                if enemies is not None and enemies.text:
                    enemies.text = ", ".join(name.strip() for name in enemies.text.split(",")
                                             if name.strip().lower() != ally.lower())
                allies = faction.find("Allies")
                if allies is None:
                    allies = ET.SubElement(faction, "Allies")
                allies.text = ", ".join(filter(None, [(allies.text or "").strip(), ally]))
            factions.write(xml / faction_file, encoding="utf-8", xml_declaration=True)
            chain.insert(0, overlay)
        report, driver = directory / "report.json", directory / "driver.gd"
        driver.write_text(REMAKE_DRIVER % {"directory": json.dumps(directory.as_posix())}, encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "GC_Full_Web_Way_Imperial", "--eawr-galactic-paused", "yes",
            "--eawr-galactic-dismiss-story", "yes", "--eawr-mod-root", ";".join(map(str, chain)),
            "--eawr-game-root", support.GAME_ROOT, "--eawr-report", str(report)],
            cwd=support.ROOT, capture_output=True, text=True, timeout=600, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        print("REMAKE-GROUND-EYE", directory, flush=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        rows = json.loads((directory / "rows.json").read_text(encoding="utf-8"))
        self.assertEqual(len(rows), 6, rows)
        self.assertTrue(all(row["dragging"] for row in rows), rows)
        by_tag = {row["tag"]: row for row in rows}
        self.assertEqual(by_tag["corulag"]["highlight"], "ground_presence_37", by_tag["corulag"])
        self.assertEqual(by_tag["teta"]["highlight"], "ground_presence_50", by_tag["teta"])
        if staged:
            corulag = next(slot for slot in by_tag["corulag"]["slots"] if slot["name"] == "ground_presence_37")
            self.assertEqual(corulag["alpha"], 255, corulag)
            self.assertEqual(by_tag["carida"]["highlight"], "ground_presence_31", by_tag["carida"])
            planets = {row["name"]: row for row in json.loads(report.read_text(encoding="utf-8"))["planets"]}
            self.assertEqual(planets["Aargau_WW"]["faction"], "Neutral")

    def _drag_on_a_real_galaxy(self, script, prefix, paused):
        directory = pathlib.Path(os.environ.get("EAWR_EYE_OUT") or tempfile.mkdtemp(prefix=prefix))
        directory.mkdir(parents=True, exist_ok=True)
        driver, report = directory / "driver.gd", directory / "report.json"
        driver.write_text(script % {"directory": json.dumps(directory.as_posix())}, encoding="utf-8")
        campaign = os.environ.get("EAWR_EYE_CAMPAIGN", "Sandbox_Origin_Rebel")
        # The stock start owns one planet next to unowned ones, so no allied planet is reachable: give the active faction a
        # second planet by copying one of its own structure rows onto a planet its path reaches (the neighbour of the first).
        from tools.inventory.corpus import Corpus
        source = Corpus(pathlib.Path(support.GAME_ROOT)).read_effective("foc", "data/xml/" + CAMPAIGN_FILE)
        self.assertIsNotNone(source)
        tree = ET.fromstring(source.data)
        node = next((item for item in tree if item.get("Name") == campaign), None)
        self.assertIsNotNone(node, "%s has no campaign %s" % (CAMPAIGN_FILE, campaign))
        active = (node.findtext("Starting_Active_Player") or "").strip()
        self.assertTrue(active, "%s names no Starting_Active_Player" % campaign)
        rows = [[value.strip() for value in row.text.split(",")] for row in node.iter("Starting_Forces")]
        print("EYE_ROWS=", [row for row in rows if row[0] == active])
        kind = os.environ.get("EAWR_EYE_KIND", "Star_Base")
        structure = next((row[-1] for row in rows if row[0] == active and kind in row[-1]), None)
        self.assertIsNotNone(structure, "%s has no Starting_Forces row of %s with %s" % (campaign, active, kind))
        ET.SubElement(node, "Starting_Forces").text = "%s, %s, %s" % (active, os.environ.get("EAWR_EYE_SECOND", "Yavin"), structure)
        xml = directory / "mod" / "Data" / "XML"
        xml.mkdir(parents=True)
        (xml / CAMPAIGN_FILE).write_bytes(ET.tostring(tree, encoding="utf-8"))
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", campaign, "--eawr-galactic-paused", "yes" if paused else "no", "--eawr-galactic-dismiss-story", "yes",
            "--eawr-mod-root", str(directory / "mod"), "--eawr-game-root", support.GAME_ROOT, "--eawr-lighting", "sh", "--eawr-environment", "map", "--eawr-shadows", "on",
            "--eawr-report", str(report)], cwd=support.ROOT, capture_output=True, text=True, timeout=600, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        print("EYE-DIRECTORY", directory)
        print("\n".join(line for line in result.stdout.splitlines() if line.startswith("EYE_")))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        rows = {row["tag"]: row for row in json.loads((directory / "rows.json").read_text(encoding="utf-8"))}
        return rows, json.loads(report.read_text(encoding="utf-8"))

    def test_held_ground_stack_over_another_planets_orbit_slot(self):
        # GFDH-01 / GGS-04 (owner decision 2026-12-16): the hover highlight shows on the stack's own planet's slot and on
        # another reachable planet's, and a release on the latter moves there asking for that slot.
        rows, data = self._drag_on_a_real_galaxy(ORBIT_DRIVER, "eawr-ground-orbit-eye-", False)
        self.assertIn("other", rows, "no orbit slot was held over; see the EYE_ lines")
        self.assertEqual([rows["own"]["highlight"], rows["other"]["highlight"]], [True, True], rows)
        self.assertEqual(data["ground_hud"]["launch_orders"], 1, data["ground_hud"])
        path = data["ground_hud"]["launch"]["path"]
        self.assertTrue(len(path) >= 2 and path[0] == int(rows["own"]["planet"]) != path[-1], data["ground_hud"]["launch"])
        self.assertIn(data["ground_hud"]["launch"]["arrival_slot"], (0, 1, 2), data["ground_hud"]["launch"])

    def test_held_ground_stack_shows_slots_on_a_real_galaxy(self):
        rows, _ = self._drag_on_a_real_galaxy(DRIVER, "eawr-ground-slots-eye-", True)
        self.assertIn("held", rows, "no ground stack was held; see the EYE_ lines")
        self.assertTrue(rows["held"]["slots"], rows)
        self.assertFalse(rows["idle"]["slots"], rows)
        self.assertEqual(rows["released"]["slots"], [], "nothing stays lit after the release")


if __name__ == "__main__":
    unittest.main()
