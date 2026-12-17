"""#10333: every button the Revised layer adds on the galaxy, in every state, as pictures (normal, hover, pressed, disabled).

The buttons: the build tray's handle and its cards (the add-on tray, and the replacing tray the layer ships), the replacing
tray's queue strip (a stacked entry, a single entry, the "+N" entry) and the planet finder button on the minimap. Each is
photographed in a real window (the viewer's own readback) on stock, Remake and Awakening of the Clone Wars, named
<mod>-<button>-<state>.png under EAWR_BUTTON_STATES_OUT (default: <temp>/button-states). The test fails when a picture of a
state is missing; the rest is judged by eye on the pictures (the log beside them counts the opaque pixels of each). Mods that the host does not have are skipped.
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
STOCK_CAMPAIGN = "Sandbox_Equal_Footing_Empire"
STATES = ("normal", "hover", "pressed", "disabled")

DRIVER = '''extends SceneTree
var tab = JSON.parse_string(%(tab)s)
var mode = %(mode)s
var out_dir = %(out)s
var prefix = %(prefix)s
var log = {"shots": [], "props": {}, "notes": []}
var away = Vector2(2, 2)
func _initialize(): call_deferred("_start")
func _start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
    call_deferred("_run")
func frames(count):
    for i in count: await process_frame
func seconds(value):
    await create_timer(value).timeout
func move(position):
    var motion = InputEventMouseMotion.new()
    motion.position = position
    motion.global_position = position
    Input.parse_input_event(motion)
func button(position, index, down):
    var event = InputEventMouseButton.new()
    event.button_index = index
    event.pressed = down
    event.position = position
    event.global_position = position
    event.button_mask = (1 << (index - 1)) if down else 0
    Input.parse_input_event(event)
func click(position):
    move(position)
    button(position, MOUSE_BUTTON_LEFT, true)
    button(position, MOUSE_BUTTON_LEFT, false)
func visible_named(name):
    var found = []
    for node in root.find_children(name, "Control", true, false):
        if node.is_visible_in_tree() and node.get_global_rect().size.x > 2: found.append(node)
    return found
func shot(label, node):
    await frames(6)
    await RenderingServer.frame_post_draw
    var image = root.get_texture().get_image()
    var rect = node.get_global_rect().grow(14.0)
    var bounds = Rect2(Vector2(), Vector2(image.get_width(), image.get_height()))
    rect = rect.intersection(bounds)
    var crop = image.get_region(Rect2i(rect))
    var opaque = 0
    for y in crop.get_height():
        for x in crop.get_width():
            if crop.get_pixel(x, y).a > 0.05: opaque += 1
    crop.resize(crop.get_width() * 3, crop.get_height() * 3, Image.INTERPOLATE_NEAREST)
    var file = out_dir + "/" + prefix + "-" + label + ".png"
    crop.save_png(file)
    var tint = []
    for child in node.get_children():
        if child is TextureRect:
            tint = [child.self_modulate.r, child.self_modulate.g, child.self_modulate.b, child.self_modulate.a]
            break
    log["shots"].append({"tint": tint, "label": label, "file": file, "opaque": opaque, "rect": [rect.position.x, rect.position.y, rect.size.x, rect.size.y]})
func props(label, node):
    var row = {"class": node.get_class(), "disabled": node.disabled if "disabled" in node else null}
    if node is TextureButton:
        row["normal"] = node.texture_normal != null
        row["hover"] = node.texture_hover != null
        row["pressed"] = node.texture_pressed != null
        row["disabled_art"] = node.texture_disabled != null
    log["props"][label] = row
func states(name, node, index = MOUSE_BUTTON_LEFT, natural_disabled = false):
    props(name, node)
    var centre = node.get_global_rect().get_center()
    move(away)
    await shot(name + "-normal", node)
    if natural_disabled:
        await shot(name + "-disabled", node)
        return
    move(centre)
    await shot(name + "-hover", node)
    button(centre, index, true)
    await shot(name + "-pressed", node)
    move(away)
    await frames(2)
    button(away, index, false)
    await frames(3)
    var was = node.disabled
    # The game sets a button's disabled flag again every frame (the finder's gates, a card's choice): hold it after them.
    var holder = Node.new()
    var script = GDScript.new()
    script.source_code = "extends Node
var target
func _process(_delta):
	if target != null and is_instance_valid(target): target.set_disabled(true)
"
    script.reload()
    holder.set_script(script)
    holder.process_priority = 100000
    holder.set("target", node)
    root.add_child(holder)
    move(away)
    await frames(2)
    await shot(name + "-disabled", node)
    holder.set_process(false)
    root.remove_child(holder)
    holder.free()
    node.set_disabled(was)
    await frames(3)
func finish():
    var file = FileAccess.open(out_dir + "/" + prefix + "-log.json", FileAccess.WRITE)
    file.store_string(JSON.stringify(log))
    file.close()
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
func _run():
    var waited = 0.0
    while root.find_child("GalacticBuildTrayHandle", true, false) == null or not root.find_child("GalacticBuildTrayHandle", true, false).is_visible_in_tree():
        await seconds(0.5)
        waited += 0.5
        if waited > 90.0: break
    await seconds(2.0)
    if tab != null:
        click(Vector2(tab[0], tab[1]))
        await seconds(1.5)
    move(away)
    await seconds(1.0)
    if mode == "none":
        finish()
        return
    var handle = root.find_child("GalacticBuildTrayHandle", true, false)
    if mode == "addon" and handle != null and handle.is_visible_in_tree():
        # The add-on tray's panel opens from the handle; the handle is photographed first, closed.
        await states("handle", handle)
        click(handle.get_global_rect().get_center())
        await seconds(1.0)
    elif handle != null and handle.is_visible_in_tree():
        await states("handle", handle)
    else:
        log["notes"].append("no handle")
    var cards = visible_named("build_tray_entry")
    log["notes"].append("cards %%d" %% cards.size())
    if mode == "replace":
        var enabled = []
        for card in cards:
            if not card.disabled: enabled.append(card)
        if enabled.size() > 0:
            # Queue entries: three of the first card (a stack), one of each of the next cards, until the strip shows "+N".
            for i in 3:
                click(enabled[0].get_global_rect().get_center())
                await seconds(0.4)
            for index in range(1, enabled.size()):
                click(enabled[index].get_global_rect().get_center())
                await seconds(0.4)
            move(away)
            await seconds(1.5)
    if cards.size() > 0:
        # The first enabled card; the disabled picture is made on it by the driver (set_disabled), and one card that the
        # game itself leaves disabled (not affordable or locked), when there is one, is photographed as it is.
        var first = null
        var natural = null
        for card in visible_named("build_tray_entry"):
            if card.disabled and natural == null: natural = card
            if not card.disabled and first == null: first = card
        if first != null: await states("card", first)
        if natural != null: await states("card-unavailable", natural, MOUSE_BUTTON_LEFT, true)
    if mode == "replace":
        var slots = []
        for slot in visible_named("build_tray_queue_*"):
            slots.append(slot)
        log["notes"].append("queue slots %%d" %% slots.size())
        var more = null
        var stack = null
        var single = null
        for slot in slots:
            if slot.disabled:
                if more == null: more = slot
                continue
            var counted = false
            for child in slot.get_children():
                if child is Control and child.get_class() == "EawrHudText" and str(child.get("text")).strip_edges() != "" and str(child.get("text")) != "1":
                    counted = true
            if counted and stack == null: stack = slot
            elif single == null: single = slot
        if stack != null: await states("queue-stack", stack, MOUSE_BUTTON_RIGHT)
        if single != null: await states("queue-single", single, MOUSE_BUTTON_RIGHT)
        if more != null: await states("queue-more", more, MOUSE_BUTTON_RIGHT, true)
        var finder = root.find_child("b_planet_finder", true, false)
        if finder != null and finder.is_visible_in_tree(): await states("planet-finder", finder)
        else: log["notes"].append("no planet finder")
    finish()
'''


def centre(rect):
    return [rect[0] + rect[2] / 2, rect[1] + rect[3] / 2]


def workshop_folder(item):
    bases = []
    if os.environ.get("EAWR_REMAKE_MOD_ROOT"):
        bases.append(pathlib.Path(os.environ["EAWR_REMAKE_MOD_ROOT"]).parent)
    if GAME_ROOT:
        bases.append(pathlib.Path(GAME_ROOT).parents[1] / "workshop/content/32470")
    explicit = os.environ.get("EAWR_MOD_ROOT_" + item)
    if explicit and pathlib.Path(explicit).is_dir():
        return pathlib.Path(explicit)
    return next((base / item for base in bases if (base / item).is_dir()), None)


@unittest.skipUnless(RUNTIME and GAME_ROOT and os.environ.get("EAWR_GODOT_EXECUTABLE"), "requires the GPU viewer and installed FoC")
class AddedButtonStates(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-button-states-"))
        cls.out = pathlib.Path(os.environ.get("EAWR_BUTTON_STATES_OUT") or pathlib.Path(tempfile.gettempdir()) / "button-states")
        cls.out.mkdir(parents=True, exist_ok=True)
        cls.layer = cls.directory / "revised"
        xml = cls.layer / "Data/XML"
        xml.mkdir(parents=True)
        for name in ("RevisedBuildTray.xml", "RevisedBuildTrayGroups.xml"):
            shutil.copyfile(ROOT / "tools/revised_build_tray" / name, xml / name)
        shutil.copyfile(ROOT / "tools/revised_planet_search/RevisedPlanetSearch.xml", xml / "RevisedPlanetSearch.xml")
        planet_finder_layer.install_art(cls.layer)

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

    def stock_roots(self):
        """The tray test's overflowing start: tech 5, a level 5 star base at Coruscant, credits, a 16 slot bar."""
        from tools.inventory.corpus import Corpus

        mod = self.directory / "stock-mod"
        xml = mod / "Data/XML"
        xml.mkdir(parents=True)
        corpus = Corpus(pathlib.Path(GAME_ROOT))
        tree = ET.fromstring(corpus.read_effective("foc", "data/xml/campaigns_underworld_gc.xml").data)
        campaign = next(node for node in tree if node.get("Name") == STOCK_CAMPAIGN)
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
        constants = ET.fromstring(corpus.read_effective("foc", "data/xml/gameconstants.xml").data)
        for old in constants.findall("Strategic_Command_Bar_Buildable_Row_Count"):
            constants.remove(old)
        ET.SubElement(constants, "Strategic_Command_Bar_Buildable_Row_Count").text = "16"
        (xml / "GameConstants.xml").write_bytes(ET.tostring(constants, encoding="utf-8"))
        return STOCK_CAMPAIGN, [mod], None

    def remake_roots(self):
        mod = workshop_folder("1770851727")
        if mod is None:
            self.skipTest("the Remake mod is not on this host")
        campaign = "GC_Mini_Web_Way_Imperial"
        return campaign, [self.staged_start("remake", mod, campaign, 5, "Empire", "Coruscant", []), mod], "Coruscant"

    def aotcw_roots(self):
        mod = workshop_folder("3387971722")
        if mod is None:
            self.skipTest("Awakening of the Clone Wars is not on this host")
        campaign = "Story_Awakening_of_the_Clone_Wars_Republic"
        structures = ["E_Shipyard_FighterModule", "E_Shipyard_FrigateModule", "Rep_Barracks_Level_3",
                      "Rep_Ground_Light_Vehicle_Factory", "Rep_Ground_Heavy_Vehicle_Factory", "Jedi_Academy"]
        return campaign, [self.staged_start("aotcw", mod, campaign, 5, "Empire", "Coruscant", structures), mod], "Coruscant"

    def launch(self, name, campaign, roots, *, addon, mode, prefix, tab=None, focus=None, report_only=False):
        lines = ["eawr-settings 1", "revised_layer_enabled=1", "revised_layer_path=" + self.layer.as_posix()]
        if addon:
            lines += ["gameplay.galactic_build_tray=1", "migrate.build_tray_choices=1"]
        settings = self.directory / (name + ".cfg")
        settings.write_text("\n".join(lines) + "\n", encoding="utf-8")
        report, driver = self.directory / (name + ".json"), self.directory / (name + ".gd")
        driver.write_text(DRIVER % {"tab": repr(json.dumps(tab)), "mode": json.dumps(mode), "out": json.dumps(self.out.as_posix()),
                                    "prefix": json.dumps(prefix)}, encoding="utf-8")
        arguments = ["--eawr-galactic", campaign, "--eawr-game-root", GAME_ROOT, "--eawr-galactic-paused", "yes",
                     "--eawr-galactic-dismiss-story", "yes", "--eawr-galactic-ai", "off", "--eawr-settings-file", str(settings),
                     "--eawr-report", str(report), "--eawr-environment", "map", "--eawr-lighting", "sh",
                     "--eawr-shadows", "on", "--eawr-audio", "off"]
        if roots:
            arguments += ["--eawr-mod-root", ";".join(str(r) for r in roots)]
        if focus:
            arguments += ["--eawr-galactic-focus", str(focus), "--eawr-galactic-flight-ms", "750"]
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1920x1080", "--path",
                                 str(ROOT / "apps/viewer/project"), "--script", str(driver), "--", *arguments],
                                cwd=ROOT, capture_output=True, text=True, timeout=1500, check=False)
        log = result.stdout + result.stderr
        (self.out / (name + ".log")).write_text(log, encoding="utf-8")
        self.assertTrue(report.is_file(), log[-3000:])
        self.assertEqual(result.returncode, 0, log[-3000:])
        return json.loads(report.read_text(encoding="utf-8"))

    def photograph(self, mod_name, roots_of):
        campaign, roots, planet = roots_of()
        # First run: where the space tab and the planet are on this screen (no pictures).
        galaxy = self.launch(mod_name + "-probe", campaign, roots, addon=False, mode="none", prefix=mod_name + "-probe")
        control = next((c for c in galaxy["command_bar"]["controls"] if c["name"] == "b_space_tab" and c.get("hit_rect")), None)
        tab = centre(control["hit_rect"]) if control else None
        focus = next((p["id"] for p in galaxy["planets"] if planet and p["name"].lower() == planet.lower()), None)
        for mode in ("addon", "replace"):
            prefix = "%s-%s" % (mod_name, mode)
            self.launch(prefix, campaign, roots, addon=(mode == "addon"), mode=mode, prefix=prefix, tab=tab, focus=focus)
            log = json.loads((self.out / (prefix + "-log.json")).read_text(encoding="utf-8"))
            labels = {shot["label"] for shot in log["shots"]}
            wanted = {"handle-" + state for state in STATES} | {"card-" + state for state in STATES}
            if mode == "replace":
                wanted |= {"planet-finder-" + state for state in STATES}
            self.assertEqual(sorted(wanted - labels), [], (prefix, log["notes"], sorted(labels)))
            if mode == "replace":
                # The finder's art authors no state pictures: its icon shows hover, press and disabled by its tint.
                tints = {shot["label"]: shot["tint"] for shot in log["shots"]}
                for state in STATES[1:]:
                    self.assertNotEqual(tints["planet-finder-" + state], tints["planet-finder-normal"], (prefix, state, tints))

    def test_stock(self):
        self.photograph("stock", self.stock_roots)

    def test_remake(self):
        self.photograph("remake", self.remake_roots)

    def test_aotcw(self):
        self.photograph("aotcw", self.aotcw_roots)


if __name__ == "__main__":
    unittest.main()
