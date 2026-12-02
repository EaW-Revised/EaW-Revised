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


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticGroundSlotsEye(unittest.TestCase):
    def test_held_ground_stack_shows_slots_on_a_real_galaxy(self):
        directory = pathlib.Path(os.environ.get("EAWR_EYE_OUT") or tempfile.mkdtemp(prefix="eawr-ground-slots-eye-"))
        directory.mkdir(parents=True, exist_ok=True)
        driver, report = directory / "driver.gd", directory / "report.json"
        driver.write_text(DRIVER % {"directory": json.dumps(directory.as_posix())}, encoding="utf-8")
        campaign = os.environ.get("EAWR_EYE_CAMPAIGN", "Sandbox_Origin_Rebel")
        # The stock start owns one planet next to unowned ones, so no allied planet is reachable: give the active faction a
        # second planet by copying one of its own structure rows onto a planet its path reaches (the neighbour of the first).
        from tools.inventory.corpus import Corpus
        source = Corpus(pathlib.Path(support.GAME_ROOT)).read_effective("foc", "data/xml/" + CAMPAIGN_FILE)
        self.assertIsNotNone(source)
        tree = ET.fromstring(source.data)
        node = next(item for item in tree if item.get("Name") == campaign)
        active = node.findtext("Starting_Active_Player").strip()
        rows = [[value.strip() for value in row.text.split(",")] for row in node.iter("Starting_Forces")]
        print("EYE_ROWS=", [row for row in rows if row[0] == active])
        kind = os.environ.get("EAWR_EYE_KIND", "Star_Base")
        structure = next(row[-1] for row in rows if row[0] == active and kind in row[-1])
        ET.SubElement(node, "Starting_Forces").text = "%s, %s, %s" % (active, os.environ.get("EAWR_EYE_SECOND", "Yavin"), structure)
        xml = directory / "mod" / "Data" / "XML"
        xml.mkdir(parents=True)
        (xml.parent / "MegaFiles.xml").write_text("<Mega_Files><File>Absent.meg</File></Mega_Files>", encoding="utf-8")
        (xml / CAMPAIGN_FILE).write_bytes(ET.tostring(tree, encoding="utf-8"))
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", campaign, "--eawr-galactic-paused", "yes", "--eawr-galactic-dismiss-story", "yes",
            "--eawr-mod-root", str(directory / "mod"), "--eawr-game-root", support.GAME_ROOT, "--eawr-lighting", "sh", "--eawr-environment", "map", "--eawr-shadows", "on",
            "--eawr-report", str(report)], cwd=support.ROOT, capture_output=True, text=True, timeout=600, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        print("EYE-DIRECTORY", directory)
        print("\n".join(line for line in result.stdout.splitlines() if line.startswith("EYE_")))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        rows = {row["tag"]: row for row in json.loads((directory / "rows.json").read_text(encoding="utf-8"))}
        self.assertIn("held", rows, "no ground stack was held; see the EYE_ lines")
        self.assertTrue(rows["held"]["slots"], rows)
        self.assertFalse(rows["idle"]["slots"], rows)
        self.assertEqual(rows["released"]["slots"], [], "nothing stays lit after the release")


if __name__ == "__main__":
    unittest.main()
