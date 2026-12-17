"""#10337 / #8854: the Load Game mod list and the "Mods differ" style prompt with a long chain, in every button state.

The GPU case drives the front end's real Load Game screen (autoload probe, input through Input.parse_input_event) over a
fixture save whose mod list holds the owner's three Remake mods (mounted here under their Workshop ids, named by the
launcher names file), a mod that is not installed and a long run of further missing mods. It takes pictures of the screen
(Load disabled, a save chosen, hovered and pressed Load, Delete and Cancel) and then of the confirmation box Load raises
("Missing mod: ..." lines in the same scrolling message box the multiplayer "Mods differ" dialog uses): default, hovered
and pressed Yes/No. EAWR_MOD_DIALOG_PICTURES names a folder the pictures are copied to.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[3]

MAGIC = b"EAWRCKP\0"
SECTION_MOD_LIST = 12
REMAKE = (("1770851727", "Empire at War: Remake 4.0 - [OFFICIAL]"),
          ("2794270450", "Empire at War Remake: Clone Wars Holdout Factions Submod"),
          ("3229239424", "French Fried Taters EAW Remake + CW Holdouts SubMod (WIP)"))
EXTRA = [str(9990000 + number) for number in range(1, 15)]


def string(value):
    data = value.encode("utf-8")
    return struct.pack("<I", len(data)) + data


def description(ids):
    """The version 3 mod description of src/mods/save_description.cpp: workshop layers, no version, no checksum."""
    out = bytes([3, 1]) + struct.pack("<I", len(ids))
    for workshop_id in ids:
        out += bytes([1]) + string("workshop:" + workshop_id) + string("Workshop item " + workshop_id) + bytes([0, 0, 0])
    return out


def campaign_identity():
    """Section 0x8002 version 2 (src/platform/galactic/live_save_transport.cpp): the front end lists a save only with a campaign."""
    return (string("Sandbox_Equal_Footing_Empire") + string("") + string("EMPIRE") + string("Normal")
            + struct.pack("<I", 1) + bytes([0, 0]))


def section(section_id, version, content):
    return struct.pack("<HHHHQ", section_id, version, 1, 0, len(content)) + content


def checkpoint(tick, mod_bytes):
    payload = section(SECTION_MOD_LIST, 1, mod_bytes) + section(0x8002, 2, campaign_identity())
    out = MAGIC + struct.pack("<HH", 1, 2)
    out += struct.pack("<III", 0, 0, 0) + bytes(32 * 5)
    out += struct.pack("<QQQ", 0, tick, tick // 3)
    out += struct.pack("<QIIQ", 0, 0, 2, 0) + bytes(32)
    out += struct.pack("<Q", len(payload)) + hashlib.sha256(payload).digest() + payload
    return out


class ModNameDialogContracts(unittest.TestCase):
    def test_the_fixture_description_is_what_the_game_decodes(self):
        data = description(["1", "22"])
        self.assertEqual(data[:2], bytes([3, 1]))
        self.assertEqual(struct.unpack("<I", data[2:6])[0], 2)
        self.assertEqual(len(checkpoint(30, data)), 304 + 16 + len(data) + 16 + len(campaign_identity()))


PROBE = '''extends Node
var out := OS.get_environment("EAWR_BF_PROBE")
var stage := 0
var stage_start := 0
var started := 0
var seen_startup := false
var result := {"stages": [], "pictures": []}
func now() -> int:
    return Time.get_ticks_msec()
func go(next: int) -> void:
    stage = next
    stage_start = now()
func startup_layer_present(node: Node) -> bool:
    if node is CanvasLayer and node.get_class() == "CanvasLayer" and node.layer == 100:
        return true
    for child in node.get_children():
        if startup_layer_present(child):
            return true
    return false
func find_class_node(node: Node, wanted: String) -> Node:
    if node.get_class() == wanted:
        return node
    for child in node.get_children():
        var found := find_class_node(child, wanted)
        if found != null:
            return found
    return null
func live(node: Node) -> bool:
    return node != null and not node.is_queued_for_deletion()
func box() -> Node:
    var found := find_class_node(get_tree().root, "EawrMessageBox")
    return found if live(found) else null
func load_screen() -> Node:
    var found := find_class_node(get_tree().root, "EawrLoadGameScreen")
    return found if live(found) else null
func visible_named(node: Node, id: String) -> Control:
    if node is Control and node.name == id and node.is_visible_in_tree():
        return node
    for child in node.get_children():
        var found := visible_named(child, id)
        if found != null:
            return found
    return null
func gadget(root: Node, id: String) -> Control:
    if root == null:
        return null
    return visible_named(root, id)
func centre(control: Control) -> Vector2:
    return control.get_global_transform() * (control.size * 0.5)
func motion(position: Vector2) -> void:
    var event := InputEventMouseMotion.new()
    event.position = position
    event.global_position = position
    Input.parse_input_event(event)
func mouse(position: Vector2, pressed: bool) -> void:
    var event := InputEventMouseButton.new()
    event.position = position
    event.global_position = position
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = pressed
    event.button_mask = MOUSE_BUTTON_MASK_LEFT if pressed else 0
    Input.parse_input_event(event)
func click(control: Control) -> void:
    var at := centre(control)
    motion(at)
    mouse(at, true)
    mouse(at, false)
func picture(label: String) -> void:
    var image := get_viewport().get_texture().get_image()
    var path := out + "-" + label + ".png"
    image.save_png(path)
    result["pictures"].append({"label": label, "path": path, "size": [image.get_width(), image.get_height()]})
func note(name: String, value) -> void:
    result["stages"].append({"stage": name, "value": value, "ms": now() - started})
func note_state(label: String, control: Control) -> void:
    result["stages"].append({"stage": label, "disabled": control != null and control.disabled, "found": control != null})
func save() -> void:
    result["window"] = [get_window().size.x, get_window().size.y]
    var file := FileAccess.open(out + ".json", FileAccess.WRITE)
    file.store_string(JSON.stringify(result))
    file.close()
func _process(_delta: float) -> void:
    if started == 0:
        started = now()
        stage_start = started
    var elapsed := now() - stage_start
    match stage:
        0:
            var present := startup_layer_present(get_tree().root)
            if present:
                seen_startup = true
            if not present and ((seen_startup and elapsed > 1000) or now() - started > 20000):
                go(1)
        1:
            if elapsed > 4500:
                motion(Vector2(4, 4))
                go(2)
        2:
            if elapsed > 500:
                var button := gadget(get_tree().root, "IDC_LOAD_GAME_MAIN")
                note("load_gadget", button != null)
                if button == null:
                    go(99)
                else:
                    click(button)
                    go(3)
        3:
            var screen := load_screen()
            if screen != null and elapsed > 2500:
                note("load_open", true)
                picture("01-load-nothing-chosen")
                note_state("load-disabled", gadget(screen, "IDC_LOAD_GAME_BUTTON"))
                note_state("delete-disabled", gadget(screen, "IDC_DELETE_GAME_BUTTON"))
                var list := gadget(screen, "IDC_SAVE_GAME_LIST") as ItemList
                note("rows", list.item_count if list != null else -1)
                if list == null or list.item_count == 0:
                    go(99)
                else:
                    var rect := list.get_item_rect(0, true)
                    var at: Vector2 = list.get_global_transform() * (rect.position + rect.size * 0.5)
                    motion(at)
                    mouse(at, true)
                    mouse(at, false)
                    go(4)
            elif elapsed > 10000:
                note("load_open", false)
                go(99)
        4:
            # Give the background reader and the mod digests time: the details text replaces its placeholder.
            var chosen := gadget(load_screen(), "IDC_LOAD_GAME_BUTTON")
            if elapsed > 6000 and ((chosen != null and not chosen.disabled and elapsed > 9000) or elapsed > 90000):
                picture("02-load-save-chosen")
                var screen := load_screen()
                note_state("load-enabled", gadget(screen, "IDC_LOAD_GAME_BUTTON"))
                go(5)
        5:
            var screen := load_screen()
            var control := gadget(screen, "IDC_DELETE_GAME_BUTTON")
            if control == null:
                go(99)
            else:
                motion(centre(control))
                go(6)
        6:
            if elapsed > 700:
                picture("03-load-hover-delete")
                go(7)
        7:
            var control := gadget(load_screen(), "IDC_LOAD_CANCEL_BUTTON")
            motion(centre(control))
            go(8)
        8:
            if elapsed > 700:
                picture("04-load-hover-cancel")
                mouse(centre(gadget(load_screen(), "IDC_LOAD_CANCEL_BUTTON")), true)
                go(9)
        9:
            if elapsed > 700:
                picture("05-load-pressed-cancel")
                mouse(centre(gadget(load_screen(), "IDC_LOAD_CANCEL_BUTTON")), false)
                go(10)
        10:
            if elapsed > 1500:
                note("cancel_closed", load_screen() == null)
                # Reopen the screen, choose the save again and press Load.
                motion(Vector2(4, 4))
                var button := gadget(get_tree().root, "IDC_LOAD_GAME_MAIN")
                if button == null:
                    go(99)
                else:
                    click(button)
                    go(11)
        11:
            var screen := load_screen()
            var list := gadget(screen, "IDC_SAVE_GAME_LIST") as ItemList
            if screen != null and list != null and list.item_count > 0 and elapsed > 2500:
                var rect := list.get_item_rect(0, true)
                var at: Vector2 = list.get_global_transform() * (rect.position + rect.size * 0.5)
                motion(at)
                mouse(at, true)
                mouse(at, false)
                go(12)
            elif elapsed > 10000:
                go(99)
        12:
            var ready := gadget(load_screen(), "IDC_LOAD_GAME_BUTTON")
            if elapsed > 3000 and ((ready != null and not ready.disabled and elapsed > 9000) or elapsed > 90000):
                var control := gadget(load_screen(), "IDC_LOAD_GAME_BUTTON")
                if control == null:
                    go(99)
                else:
                    motion(centre(control))
                    go(13)
        13:
            if elapsed > 700:
                picture("06-load-hover-load")
                mouse(centre(gadget(load_screen(), "IDC_LOAD_GAME_BUTTON")), true)
                go(14)
        14:
            if elapsed > 700:
                picture("07-load-pressed-load")
                mouse(centre(gadget(load_screen(), "IDC_LOAD_GAME_BUTTON")), false)
                go(15)
        15:
            # The box first reads "Checking saved mods" (one Cancel button); the mods-differ prompt has Yes and No.
            var prompt := box()
            var no_button := gadget(prompt, "IDC_DIALOG_BOX_BUTTON_RIGHT") if prompt != null else null
            if prompt != null and elapsed > 20000 and elapsed < 20100:
                picture("98-prompt-at-20s")
            if prompt != null and no_button != null and elapsed > 1500:
                note("prompt_open", true)
                picture("08-prompt-default")
                var yes := gadget(prompt, "IDC_DIALOG_BOX_BUTTON_LEFT")
                if yes == null:
                    go(99)
                else:
                    motion(centre(yes))
                    go(16)
            elif elapsed > 900000:
                picture("99-prompt-timeout")
                note("prompt_open", false)
                go(99)
        16:
            if elapsed > 700:
                picture("09-prompt-hover-yes")
                mouse(centre(gadget(box(), "IDC_DIALOG_BOX_BUTTON_LEFT")), true)
                go(17)
        17:
            if elapsed > 700:
                picture("10-prompt-pressed-yes")
                # Release away from the button: the press is cancelled, the box stays.
                var away := Vector2(8, 8)
                motion(away)
                mouse(away, false)
                go(18)
        18:
            if elapsed > 700:
                motion(centre(gadget(box(), "IDC_DIALOG_BOX_BUTTON_RIGHT")))
                go(19)
        19:
            if elapsed > 700:
                picture("11-prompt-hover-no")
                mouse(centre(gadget(box(), "IDC_DIALOG_BOX_BUTTON_RIGHT")), true)
                go(20)
        20:
            if elapsed > 700:
                picture("12-prompt-pressed-no")
                mouse(centre(gadget(box(), "IDC_DIALOG_BOX_BUTTON_RIGHT")), false)
                go(21)
        21:
            if elapsed > 1500:
                note("prompt_closed", box() == null)
                result["done"] = true
                save()
                go(100)
        99:
            result["done"] = false
            save()
            go(100)
'''


def _wait_for(path, proc, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline and proc.poll() is None and not path.exists():
        time.sleep(.2)
    return path.exists()


@unittest.skipUnless(os.name == "nt" and os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST")
                     and os.environ.get("EAWR_EAW_GAME_ROOT"), "requires a GPU rig with the installed game")
class ModNameDialogsGpu(unittest.TestCase):
    def test_load_game_mod_list_and_prompt_pictures_with_a_long_chain(self):
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from window_close import close_windows_of
        output = Path(tempfile.mkdtemp(prefix="mod-names-"))
        saves = output / "saves"
        saves.mkdir()
        ids = [item[0] for item in REMAKE] + EXTRA
        (saves / "Remake chain.eawrsave").write_bytes(checkpoint(90, description(ids)))
        # The three Remake mods are mounted under their Workshop ids, so the game reads them as installed.
        layers = []
        for workshop_id, _ in REMAKE:
            folder = output / "steamapps" / "workshop" / "content" / "32470" / workshop_id
            (folder / "Data" / "XML").mkdir(parents=True)
            (folder / "Data" / "XML" / "Placeholder.xml").write_text("<Placeholder/>", encoding="utf-8")
            layers.append(str(folder))
        profile = output / "profile.json"
        profile.write_text(json.dumps({"format": "eawr-mod-profile", "version": 1, "id": "remake", "name": "Remake chain",
                                       "layers": [{"key": "workshop:" + i, "root": str(output / "steamapps" / "workshop" / "content" / "32470" / i)}
                                                  for i, _ in REMAKE]}), encoding="utf-8")
        names = output / "names.json"
        names.write_text(json.dumps({"version": 1, "names": {"workshop:" + i: n for i, n in REMAKE}}), encoding="utf-8")
        project = output / "project"
        shutil.copytree(ROOT / "apps/viewer/project", project)
        (project / "mod_name_probe.gd").write_text(PROBE, encoding="utf-8")
        with (project / "project.godot").open("a", encoding="utf-8") as config:
            config.write('\n[autoload]\nModNameProbe="*res://mod_name_probe.gd"\n')
        prefix = output / "mods"
        command = [os.environ["EAWR_GODOT_EXECUTABLE"], "--path", str(project), "--windowed",
                   "--resolution", "1280x720", "--log-file", str(prefix) + ".engine.log", "--",
                   "--eawr-front-end", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
                   "--eawr-mod-profile", str(profile), "--eawr-mod-names-file", str(names),
                   "--eawr-attract", "off", "--eawr-audio", "off",
                   "--eawr-save-dir", str(saves), "--eawr-report", str(prefix) + ".report.json"]
        env = dict(os.environ, EAWR_BF_PROBE=str(prefix))
        with open(str(prefix) + ".log", "w", encoding="utf-8") as log:
            proc = subprocess.Popen(command, cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
            try:
                result_path = Path(str(prefix) + ".json")
                self.assertTrue(_wait_for(result_path, proc, 1200), "probe result missing")
                info = json.loads(result_path.read_text(encoding="utf-8"))
            finally:
                close_windows_of(proc.pid)
                try:
                    proc.wait(timeout=30)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
        keep = os.environ.get("EAWR_MOD_DIALOG_PICTURES")
        if keep:
            target = Path(keep)
            target.mkdir(parents=True, exist_ok=True)
            for item in info["pictures"]:
                shutil.copy2(item["path"], target / Path(item["path"]).name)
            (target / "probe.json").write_text(json.dumps(info, indent=1), encoding="utf-8")
        self.assertTrue(info.get("done"), json.dumps(info["stages"]))


if __name__ == "__main__":
    unittest.main()
