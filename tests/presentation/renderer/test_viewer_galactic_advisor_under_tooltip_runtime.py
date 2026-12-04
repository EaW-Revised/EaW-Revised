"""#9387: the droid's notification bubble never draws over a tooltip or hover card (owner 12-03; retail hierarchy).

A real pointer hover on a planet name opens the planet hover card at the advisor popup's bone point, the same place the
bubble draws, so the two overlap. The bubble's layers must sit below every hover card and tooltip of the galaxy HUD
(hud_layers.hpp), and in the picture the card covers the bubble. (An encyclopedia card of a build button hides the bubble
instead, so it cannot show the order: that one is checked by the z values only.)"""
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import unittest

from tests.presentation.renderer import test_viewer_galactic_command_bar_runtime as support

ROOT, RUNTIME, GAME_ROOT = support.ROOT, support.RUNTIME, support.GAME_ROOT
CAPTURE_DIRECTORY = "EAWR_ADVISOR_LAYER_CAPTURE_DIRECTORY"  # optional extra copy target for the PNG captures

ADVISOR = ["GalacticAdvisorBack", "GalacticAdvisorFrame", "GalacticAdvisorGlow", "GalacticAdvisorConnector",
           "GalacticApproachAdvisor"]
# Every hover card and pointer tooltip of the galaxy HUD that exists in this run.
CARDS = ["GalacticEncyclopedia", "GalacticQueueEncyclopedia", "FleetStackEncyclopedia", "GalacticConstructionTooltip",
         "GalacticHeroTooltip", "GalacticPlanetHoverPanel"]

DRIVER = '''extends SceneTree
var output = %(output)s
var frame = 0
var moved = false
func _initialize(): call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func effective_z(node):
    var z = 0
    var item = node
    while item != null:
        if item is CanvasItem:
            z += item.z_index
            if not item.z_as_relative: break
        item = item.get_parent()
    return z
func extent(node):
    # The planet hover card is a zero-size container: its drawn area is the union of its controls.
    var rect = Rect2()
    var have = false
    if node is Control and node.size.x > 0 and node.size.y > 0:
        rect = node.get_global_rect()
        have = true
    for child in node.find_children("*", "Control", true, false):
        if not child.visible or child.size.x <= 0 or child.size.y <= 0: continue
        var box = child.get_global_rect()
        rect = box if not have else rect.merge(box)
        have = true
    return [rect.position.x, rect.position.y, rect.size.x, rect.size.y] if have else []
func move_pointer():
    var best = null
    var distance = INF
    for label in root.find_children("planet_name_*", "Label", true, false):
        if not label.is_visible_in_tree(): continue
        var point = label.get_global_rect().get_center()
        var size = Vector2(root.size)
        if point.x < size.x * 0.03 or point.x > size.x * 0.78 or point.y < size.y * 0.08 or point.y > size.y * 0.65: continue
        var candidate = point.distance_squared_to(size * Vector2(0.5, 0.38))
        if candidate < distance:
            distance = candidate
            best = label
    if best == null: return false
    var position = best.get_global_rect().get_center()
    var motion = InputEventMouseMotion.new()
    motion.position = position
    motion.global_position = position
    Input.parse_input_event(motion)
    return true
func _process(_delta):
    frame += 1
    if not moved and frame > 30: moved = move_pointer()
    var label = root.find_child("GalacticApproachAdvisor", true, false)
    var card = root.find_child("GalacticPlanetHoverPanel", true, false)
    var back = root.find_child("GalacticAdvisorBack", true, false)
    var up = label != null and label.visible and label.modulate.a > 0.95 and back != null and back.visible
    var card_up = card != null and card.visible and card.get_child_count() > 0
    if moved and up and card_up:
        var z = {}
        for name in %(names)s:
            var node = root.find_child(name, true, false)
            if node != null: z[name] = {"z": effective_z(node), "visible": node.visible, "rect": extent(node) if node is Control else []}
        root.get_texture().get_image().save_png(output + "/overlap.png")
        var file = FileAccess.open(output + "/layers.json", FileAccess.WRITE)
        file.store_string(JSON.stringify({"layers": z, "frame": frame}))
        file.close()
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    if frame > 6000:
        var file = FileAccess.open(output + "/layers.json", FileAccess.WRITE)
        file.store_string(JSON.stringify({"timeout": true, "moved": moved, "bubble_up": up, "card_up": card_up,
            "label_visible": label != null and label.visible, "label_alpha": label.modulate.a if label != null else -1.0,
            "card_children": card.get_child_count() if card != null else -1}))
        file.close()
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
'''


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticAdvisorUnderTooltipRuntime(unittest.TestCase):
    capture = support.GalacticCommandBarRuntime.capture

    def run_overlap(self, width, height):
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-advisor-layer-"))
        cache = directory / "fonts"
        extracted = subprocess.run([sys.executable, str(ROOT / "tools/fonts/extract_eaw_fonts.py"),
            "--game-root", GAME_ROOT, "--out", str(cache), "--allow-unknown-build", "--json"],
            capture_output=True, text=True, timeout=120)
        self.assertEqual(extracted.returncode, 0, extracted.stdout + extracted.stderr)
        driver = directory / "driver.gd"
        driver.write_text(DRIVER % {"output": json.dumps(directory.as_posix()), "names": json.dumps(ADVISOR + CARDS)},
                          encoding="utf-8")
        report = directory / "report.json"
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "%dx%d" % (width, height),
            "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "synthetic", "--eawr-galactic-seat", "3", "--eawr-galactic-hud-fixture", "history",
            "--eawr-game-root", GAME_ROOT, "--eawr-font-cache", str(cache),
            "--eawr-lighting", "sh", "--eawr-environment", "map", "--eawr-shadows", "on",
            "--eawr-galactic-test-advisor", "--eawr-report", str(report)],
            cwd=ROOT, capture_output=True, text=True, timeout=300)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("SCRIPT ERROR:", result.stdout + result.stderr)
        data = json.loads((directory / "layers.json").read_text(encoding="utf-8"))
        self.assertNotIn("timeout", data, f"the bubble and the hover card were never up together ({directory}): {data}")
        extra = os.environ.get(CAPTURE_DIRECTORY)
        if extra:
            pathlib.Path(extra).mkdir(parents=True, exist_ok=True)
            import shutil
            shutil.copyfile(directory / "overlap.png", pathlib.Path(extra) / ("advisor-under-card-%dx%d.png" % (width, height)))
        return data["layers"], directory

    def check(self, width, height):
        layers, directory = self.run_overlap(width, height)
        label = "%dx%d (%s)" % (width, height, directory)
        bubble = [layers[name] for name in ADVISOR if name in layers]
        self.assertGreaterEqual(len(bubble), 4, "the bubble's layers exist: " + label)
        self.assertTrue(layers["GalacticPlanetHoverPanel"]["visible"], "the hover card is up: " + label)
        card_z = {name: layers[name]["z"] for name in CARDS if name in layers}
        top = max(row["z"] for row in bubble)
        for name, z in card_z.items():
            self.assertGreater(z, top, "%s draws above every layer of the bubble (%s)" % (name, label))
        # Precondition: the card and the bubble really overlap, so the order is what the picture shows.
        self.assertTrue(layers["GalacticAdvisorBack"]["rect"] and layers["GalacticPlanetHoverPanel"]["rect"],
                        "both have a drawn area: " + label)
        bx, by, bw, bh = layers["GalacticAdvisorBack"]["rect"]
        cx, cy, cw, ch = layers["GalacticPlanetHoverPanel"]["rect"]
        self.assertTrue(min(bx + bw, cx + cw) > max(bx, cx) and min(by + bh, cy + ch) > max(by, cy),
                        "the card overlaps the bubble: " + label)
        print("ADVISOR-LAYER-DIRECTORY", directory)

    def test_hover_card_over_the_bubble_at_1600x900(self):
        self.check(1600, 900)

    def test_hover_card_over_the_bubble_at_2560x1080(self):
        self.check(2560, 1080)


if __name__ == "__main__":
    unittest.main()
