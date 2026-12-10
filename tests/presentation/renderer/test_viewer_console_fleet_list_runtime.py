"""The galaxy console names only the fleets the galaxy map shows the local player (gc-list-fleets-fog-1209).

The GPU case (EAWR_GODOT_VIEWER_RUNTIME_TEST, EAWR_GODOT_EXECUTABLE, EAWR_EAW_GAME_ROOT, EAWR_REMAKE_MOD_ROOT) starts a
new single-player Remake campaign, waits for the galaxy, opens the console, runs `list fleets`, types `kill ` to read the
suggestion strip, and compares both with the fleet markers of the viewer's report (the fleets the map draws). Evidence
goes to EAWR_FLEET_LIST_EVIDENCE when it is set.
"""
import json
import os
import pathlib
import re
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
RUNTIME = os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST")
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")
MOD_ROOT = os.environ.get("EAWR_REMAKE_MOD_ROOT")
CAMPAIGNS = os.environ.get("EAWR_FLEET_LIST_CAMPAIGNS", "GC_Standard_Web_Way_Imperial,GC_Standard_Web_Way_Rebel").split(",")

DRIVER = '''extends SceneTree
var elapsed = 0.0
var phase = 0
var wait_until = 0.0
var tries = 0
var instance
var trace = {"error": "", "texts": {}}
func _initialize():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func key(code):
    for pressed in [true, false]:
        var event = InputEventKey.new()
        event.keycode = code
        event.physical_keycode = code
        event.pressed = pressed
        Input.parse_input_event(event)
func overlay():
    return instance.find_child("EawrConsoleOverlay", true, false)
func line():
    var o = overlay()
    return null if o == null else o.find_child("ConsoleInput", true, false)
func output_text():
    var o = overlay()
    var out = null if o == null else o.find_child("ConsoleOutput", true, false)
    return "" if out == null else out.get_parsed_text()
func strip():
    var o = overlay()
    var s = null if o == null else o.find_child("ConsoleSuggestions", true, false)
    return "" if s == null else s.text
func shot(name):
    DirAccess.make_dir_recursive_absolute(CAPTURE)
    var image = root.get_viewport().get_texture().get_image()
    image.save_png(CAPTURE + "/" + name + ".png")
func run_line(text):
    line().text = text
    key(KEY_ENTER)
func finish(error):
    trace["error"] = error
    trace["phase"] = phase
    var out = FileAccess.open(TRACE, FileAccess.WRITE)
    out.store_string(JSON.stringify(trace))
    quit(0 if error == "" else 2)
func _process(delta):
    elapsed += delta
    if elapsed > 900:
        finish("driver timed out at phase " + str(phase))
        return false
    if elapsed < wait_until: return false
    match phase:
        0:
            if elapsed < READY: return false
            key(KEY_QUOTELEFT)
            phase = 1; wait_until = elapsed + 1.5
        1:
            if overlay() == null:
                finish("console did not open")
                return false
            run_line("cheats")
            phase = 2; wait_until = elapsed + 1.0
        2:
            if output_text().find("Cheats are permitted") < 0:
                tries += 1
                if tries > 60:
                    trace["output"] = output_text()
                    finish("the galaxy never lent its facts to the console")
                    return false
                run_line("cheats")
                wait_until = elapsed + 5.0
                return false
            shot("1_galaxy_console")
            run_line("list fleets")
            phase = 3; wait_until = elapsed + 1.5
        3:
            trace["list_fleets"] = output_text()
            shot("2_list_fleets")
            run_line("clear")
            phase = 4; wait_until = elapsed + 0.8
        4:
            line().text = "kill "
            line().caret_column = 5
            line().text_changed.emit("kill ")
            phase = 5; wait_until = elapsed + 1.0
        5:
            trace["kill_strip"] = strip()
            shot("3_kill_suggestions")
            line().text = "list planets"
            key(KEY_ENTER)
            phase = 6; wait_until = elapsed + 1.0
        6:
            key(KEY_QUOTELEFT)
            phase = 7; wait_until = elapsed + 1.5
        7:
            shot("4_map")
            finish("")
    return false
'''


def chain():
    given = os.environ.get("EAWR_REMAKE_MOD_CHAIN")
    if given:
        return given
    root = pathlib.Path(MOD_ROOT)
    return ";".join(str(root.parent / name) for name in ("3229239424", "2794270450", "1770851727"))


def parse_list_fleets(text):
    """(ids, more): the ids of the rows `list fleets` printed (indented number first) and the `... N more` remainder."""
    ids, more = [], 0
    for row in text.splitlines():
        found = re.match(r"\s*(\d+)", row)
        if found and "visible fleets" not in row:
            ids.append(int(found.group(1)))
        tail = re.match(r"\s*\.\.\.\s+(\d+)", row)
        if tail:
            more = int(tail.group(1))
    return ids, more


@unittest.skipUnless(RUNTIME and GAME_ROOT and MOD_ROOT, "requires the viewer GPU lane, the game and the Remake mod chain")
class ConsoleFleetListGpu(unittest.TestCase):
    def run_campaign(self, campaign):
        given = os.environ.get("EAWR_FLEET_LIST_EVIDENCE")
        evidence = pathlib.Path(given) if given else pathlib.Path(tempfile.mkdtemp(prefix="fleet-list-"))
        evidence = (evidence / campaign).resolve()
        evidence.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fleet-list-run-") as temporary:
            directory = pathlib.Path(temporary).resolve()
            trace = evidence / "trace.json"
            driver = directory / "driver.gd"
            driver.write_text(DRIVER.replace("TRACE", json.dumps(str(trace).replace("\\", "/")))
                              .replace("CAPTURE", json.dumps(str(evidence).replace("\\", "/")))
                              .replace("READY", os.environ.get("EAWR_FLEET_LIST_READY", "90")), encoding="utf-8")
            settings = directory / "settings.txt"
            settings.write_text("eawr-settings 1\n", encoding="utf-8")
            report = evidence / "gc.json"
            result = subprocess.run([
                os.environ["EAWR_GODOT_EXECUTABLE"], "--render-thread", "separate", "--resolution", "1280x720",
                "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
                "--eawr-galactic", campaign, "--eawr-mod-root", chain(), "--eawr-galactic-paused", "yes",
                "--eawr-galactic-ai", "on", "--eawr-galactic-dismiss-story", "yes",
                "--eawr-game-root", GAME_ROOT, "--eawr-lighting", "sh", "--eawr-environment", "map", "--eawr-audio", "off",
                "--eawr-settings-file", str(settings), "--eawr-save-dir", str(directory / "saves"),
                "--eawr-report", str(report)],
                cwd=ROOT, capture_output=True, text=True, timeout=1500)
            log = result.stdout + result.stderr
            (evidence / "viewer.log").write_text(log, encoding="utf-8")
        self.assertTrue(trace.is_file(), log[-4000:])
        data = json.loads(trace.read_text(encoding="utf-8"))
        self.assertEqual(data["error"], "", data)
        return data, report, evidence

    def check(self, campaign):
        data, report, evidence = self.run_campaign(campaign)
        listed, more = parse_list_fleets(data["list_fleets"])
        row = {"campaign": campaign, "list_fleets_total": len(listed) + more, "list_fleets_rows": len(listed), "listed": listed,
               "kill_strip": data["kill_strip"], "list_output": data["list_fleets"]}
        if report.is_file():
            body = json.loads(report.read_text(encoding="utf-8"))
            map_rows = body.get("fleets", [])
            # A marker groups the fleets of one orbit and owner: `fleets` is how many it stands for.
            row["map_fleets_in_markers"] = sum(r.get("fleets", 1) for r in map_rows)
            row["map_own_in_markers"] = sum(r.get("fleets", 1) for r in map_rows if r.get("relation") == "own")
            row["map_transit_markers"] = sum(1 for r in map_rows if r.get("transit"))
            if "shown_fleets" in body:
                row["map_ids"] = sorted(r["fleet"] for r in body["shown_fleets"])
                row["map_fleets"] = len(row["map_ids"])
        (evidence / "result.json").write_text(json.dumps(row, indent=1), encoding="utf-8")
        print("FLEET_LIST", json.dumps({k: v for k, v in row.items() if k not in ("listed", "map_ids", "list_output", "kill_strip")}), flush=True)
        self.assertIn("visible fleets", data["list_fleets"], "the header line counts the fleets")
        if "map_ids" in row:
            self.assertEqual(row["list_fleets_total"], row["map_fleets"], row)
            self.assertTrue(set(listed) <= set(row["map_ids"]), row)
            if not more:
                self.assertEqual(sorted(listed), row["map_ids"], row)
        return row

    def test_list_fleets_equals_the_map(self):
        for campaign in CAMPAIGNS:
            with self.subTest(campaign=campaign):
                self.check(campaign)


if __name__ == "__main__":
    unittest.main()
