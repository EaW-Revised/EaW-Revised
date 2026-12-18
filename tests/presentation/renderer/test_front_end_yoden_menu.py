"""#10811 (FES-19): a mod's single-player menu (Yoden) lays the hint list over Galactic Conquest, Skirmish Battles and Back.
The case builds that layout from the installed dialog resources (the stock buttons moved down under the stock hint list) and
uses the pointer: hover New Campaign (the hint list shows over the buttons below), then click Galactic Conquest and Skirmish
Battles and reach their setup screens.

    pwsh tools/rig/Invoke-RigSuite.ps1 -Suite tests/presentation/renderer/test_front_end_yoden_menu.py -RemoteViewer -Machine <host>
"""
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from megx import read_index  # noqa: E402

DIALOGS = "data/resources/guidialog/guidialogs.rc"
MENU = "IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG DIALOGEX"
# Every control of the menu except the hint list moves down by this many dialog units: the buttons land under the list.
SHIFT = 94
CONTROLS = ("IDC_NEW_CAMPAIGN_BUTTON", "IDC_CUSTOM_CAMPAIGN_BUTTON", "IDC_SKIRMISH_GAMES_BUTTON", "IDC_BACK_BUTTON_MAIN",
            "IDC_STATIC_OPTIONS")


def installed_dialogs(game_root):
    for name in ("Patch2.meg", "Patch.meg", "config.meg"):
        meg = Path(game_root) / "corruption" / "Data" / name
        if not meg.is_file():
            continue
        for entry in read_index(meg):
            if entry.name.replace("\\", "/").lower() == DIALOGS:
                with meg.open("rb") as stream:
                    stream.seek(entry.offset)
                    return stream.read(entry.size).decode("latin-1")
    return None


def overlapping_menu(text):
    begin = text.index(MENU)
    end = text.index("\nEND", begin)
    block = text[begin:end]
    for control in CONTROLS:
        # x,y follow the control's id, possibly over a line break.
        block, count = re.subn(r"(" + control + r",\s*-?\d+,\s*)(\d+)", lambda m: m[1] + str(int(m[2]) + SHIFT), block)
        if count != 1:
            raise ValueError("the single-player menu has no single " + control)
    return text[:begin] + block + text[end:]

DRIVER = '''extends SceneTree
var clock = 0.0
var step = 0
var next_at = 8.0
var instance
var queue = [["IDC_MAIN_MENU_SINGLE_PLAYER_GAMES", "single_player"], ["IDC_NEW_CAMPAIGN_BUTTON", "hover"],
    ["IDC_CUSTOM_CAMPAIGN_BUTTON", "campaign_setup"], ["IDC_CANCEL_BUTTON", "single_player"], ["IDC_NEW_CAMPAIGN_BUTTON", "hover"],
    ["IDC_SKIRMISH_GAMES_BUTTON", "skirmish_setup"]]
func _initialize(): call_deferred("_start")
func _start():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func shown(name):
    for node in instance.find_children(name, "Control", true, false):
        if node.is_visible_in_tree(): return node
    return null
func motion(at):
    var event = InputEventMouseMotion.new()
    event.position = at
    event.global_position = at
    root.push_input(event, true)
func button(at, pressed):
    var event = InputEventMouseButton.new()
    event.button_index = MOUSE_BUTTON_LEFT
    event.pressed = pressed
    event.position = at
    event.global_position = at
    root.push_input(event, true)
func _process(delta):
    clock += delta
    if clock < next_at: return false
    if queue.is_empty():
        print("EAWR-YODEN done")
        quit(0)
        return true
    var entry = queue[0]
    var control = shown(entry[0])
    if control == null:
        if clock > next_at + 120.0:
            print("EAWR-YODEN missing ", entry[0])
            quit(1)
            return true
        return false
    var at = control.get_global_transform_with_canvas() * (control.size / 2.0)
    if step == 0:
        motion(at)
        step = 1
        next_at = clock + 0.5
    elif entry[1] == "hover":
        var hint = shown("IDC_HINT_LIST")
        print("EAWR-YODEN hint shown=", hint != null)
        root.get_viewport().get_texture().get_image().save_png(OS.get_environment("EAWR_YODEN_OUT") + "/hint.png")
        step = 0
        queue.pop_front()
    elif step == 1:
        button(at, true)
        step = 2
        next_at = clock + 0.2
    else:
        button(at, false)
        print("EAWR-YODEN clicked ", entry[0])
        step = 0
        queue.pop_front()
        next_at = clock + 4.0
    return false
'''


@unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
                     "requires the GPU viewer and installed FoC")
class OverlappingHintListMenu(unittest.TestCase):
    def test_galactic_conquest_and_skirmish_take_clicks_under_the_hint_list(self):
        stock = installed_dialogs(os.environ["EAWR_EAW_GAME_ROOT"])
        self.assertIsNotNone(stock, "the installed dialog resources were not found")
        output = Path(tempfile.mkdtemp(prefix="eawr-yoden-menu-"))
        mod = output / "mod"
        (mod / "Data" / "Resources" / "GUIDialog").mkdir(parents=True)
        (mod / "Data" / "Resources" / "GUIDialog" / "GUIDIALOGS.RC").write_bytes(overlapping_menu(stock).encode("latin-1"))
        driver = output / "driver.gd"
        driver.write_text(DRIVER, encoding="utf-8")
        result = subprocess.run(
            [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720", "--path", str(ROOT / "apps/viewer/project"),
             "--script", str(driver), "--", "--eawr-front-end", "--eawr-attract", "off", "--eawr-audio", "off",
             "--eawr-skip-intros", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"], "--eawr-mod-root", str(mod)],
            cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=900,
            env=dict(os.environ, EAWR_YODEN_OUT=str(output)))
        (output / "yoden.log").write_text(result.stdout, encoding="utf-8")
        print("menu walk output:", output)
        log = result.stdout
        self.assertIn("EAWR-YODEN done", log, log[-6000:])
        self.assertIn("EAWR-YODEN hint shown=true", log, log[-6000:])
        screens = re.findall(r"EAWR front end screen: (\w+)", log)
        for screen in ("campaign_setup", "skirmish_setup"):
            self.assertIn(screen, screens, log[-6000:])


if __name__ == "__main__":
    unittest.main()
