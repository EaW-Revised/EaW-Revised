"""#9399: the galaxy HUD's income readouts open the retail hover panel (and keep the plain title label, as retail does).

The viewer runs in a real window (a size the rig can hold: 1600x900 and 2560x1080) and a driver puts the pointer on one
readout, waits out the hover delay and saves the root viewport. The report's `hover_panel` is the panel on screen, its
`hover_labels` every readout label with its native tooltip. Checks, per readout:
  * the panel for the readout is up, its title is the readout's authored text (not the key);
  * the income panels list rows, the total row last, and every row amount is a signed whole number;
  * the readout keeps the plain label of its title key beside the panel, as retail does.
Pictures: EAWR_INCOME_PICTURES_DIR keeps the root viewport of each run (stock FoC, and the Remake 4.0 chain when
EAWR_REMAKE_MOD_ROOT is set) for the retail side-by-side sheets.
"""
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

from tests.presentation.renderer import test_viewer_galactic_command_bar_runtime as support

SIZES = [tuple(int(part) for part in item.split("x"))
         for item in os.environ.get("EAWR_INCOME_SIZES", "1600x900,2560x1080").split(",")]
REMAKE_CHAIN = ("3229239424", "2794270450", "1770851727")
READOUTS = ("Text_Day_Credits", "Text_Planetary_Income", "Text_Tech_Level")

DRIVER = '''extends SceneTree
var elapsed = 0.0
var moved_at = -1.0
var dismissed = false
var instance
func _initialize():
    instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
    root.mode = Window.MODE_WINDOWED
    root.size = Vector2i(WIDTH, HEIGHT)
    root.position = Vector2i(0, 0)
func finish(code):
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit(code)
func _process(delta):
    elapsed += delta
    if elapsed > 300.0:
        finish(2)
        return false
    if DISMISS and not dismissed and elapsed > SETTLE - 5.0:
        # A story campaign opens its objectives dialog over the readouts.
        dismissed = true
        for pressed in [true, false]:
            var key = InputEventKey.new()
            key.keycode = KEY_ESCAPE
            key.physical_keycode = KEY_ESCAPE
            key.pressed = pressed
            Input.parse_input_event(key)
    var target = root.find_child(TARGET, true, false)
    if target == null or not target.is_visible_in_tree() or elapsed < SETTLE: return false
    var position = target.get_global_rect().get_center()
    var motion = InputEventMouseMotion.new()
    motion.position = position
    motion.global_position = position
    Input.parse_input_event(motion)
    if moved_at < 0.0: moved_at = elapsed
    if elapsed - moved_at > HOLD:
        root.get_viewport().get_texture().get_image().save_png(PICTURE)
        var client = FileAccess.open(CLIENT, FileAccess.WRITE)
        client.store_string(JSON.stringify([root.size.x, root.size.y]))
        client.close()
        finish(0)
    return false
'''


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticIncomePanelsRuntime(unittest.TestCase):
    def run_viewer(self, name, readout, width, height, campaign, seat=None, chain=None, fixture=None, focus=None, dismiss=False):
        keep = os.environ.get("EAWR_INCOME_PICTURES_DIR")
        base = pathlib.Path(keep) if keep else pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-income-"))
        directory = base / f"{name}_{width}x{height}"
        directory.mkdir(parents=True, exist_ok=True)
        cache = directory / "fonts"
        if not cache.exists():
            extracted = subprocess.run([sys.executable, str(support.ROOT / "tools/fonts/extract_eaw_fonts.py"),
                "--game-root", support.GAME_ROOT, "--out", str(cache), "--allow-unknown-build", "--json"],
                capture_output=True, text=True, timeout=120)
            self.assertEqual(extracted.returncode, 0, extracted.stdout + extracted.stderr)
        # The shipped breakdown definition lives in the Revised layer; mount a layer holding just that file.
        layer = directory / "revised"
        (layer / "Data/XML").mkdir(parents=True, exist_ok=True)
        shutil.copyfile(support.ROOT / "tools/revised_income_breakdown/RevisedIncomeBreakdown.xml",
                        layer / "Data/XML/RevisedIncomeBreakdown.xml")
        settings = directory / "settings.cfg"
        settings.write_text("eawr-settings 1\nrevised_layer_enabled=1\nrevised_layer_path=" + layer.as_posix() + "\n",
                            encoding="utf-8")
        picture = directory / f"{readout}.png"
        client = directory / f"{readout}-client.json"
        driver = directory / f"{readout}.gd"
        driver.write_text(DRIVER.replace("WIDTH", str(width)).replace("HEIGHT", str(height))
            .replace("DISMISS", "true" if dismiss else "false").replace("TARGET", json.dumps(readout)).replace("SETTLE", "20.0").replace("HOLD", "4.0")
            .replace("PICTURE", json.dumps(picture.as_posix())).replace("CLIENT", json.dumps(client.as_posix())),
            encoding="utf-8")
        report = directory / f"{readout}.json"
        args = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", f"{width}x{height}",
            "--path", str(support.ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", campaign, "--eawr-galactic-paused", "yes",
            "--eawr-game-root", support.GAME_ROOT, "--eawr-font-cache", str(cache),
            "--eawr-lighting", "sh", "--eawr-environment", "map", "--eawr-shadows", "on",
            "--eawr-settings-file", str(settings), "--eawr-report", str(report)]
        if seat is not None:
            args += ["--eawr-galactic-seat", str(seat)]
        if fixture:
            args += ["--eawr-galactic-hud-fixture", fixture]
        if focus is not None:
            args += ["--eawr-galactic-focus", str(focus)]
        if chain:
            args += ["--eawr-mod-root", ";".join(chain)]
        result = subprocess.run(args, cwd=support.ROOT, capture_output=True, text=True, timeout=600)
        (directory / f"{readout}.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        print(f"INCOME-PANEL {name} {readout} {width}x{height}", picture, flush=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue(picture.is_file() and report.is_file())
        self.report = json.loads(report.read_text(encoding="utf-8"))
        return self.report["command_bar"]

    def assert_panel(self, bar, readout):
        panel = bar["hover_panel"]
        self.assertIsNotNone(panel, f"the {readout} hover panel is up")
        self.assertEqual(panel["name"], readout)
        self.assertTrue(panel["title"] and not panel["title"].startswith("TEXT_"), panel["title"])
        labels = {row["name"]: row for row in bar["hover_labels"]}
        self.assertTrue(labels[readout]["panel"])
        # Retail shows the plain label of the first tooltip key beside the panel (the owner's retail pictures): it is the title.
        self.assertEqual(labels[readout]["tooltip"], panel["title"])
        if readout == "Text_Tech_Level":
            self.assertTrue(panel["description"] and not panel["description"].startswith("TEXT_"))
            return
        rows = panel["rows"]
        if readout == "Text_Day_Credits":
            self.assertTrue(rows, "the total panel lists the income rows")
        for label, amount, _indent, _gap in rows:
            self.assertTrue(label and not label.startswith("TEXT_"), label)
            self.assertRegex(amount, r"^[+-]?\d+(\.\d+)?$|^x\d")
        # The total is the APPLIED income: the total row equals the credits the readout beside it announces per month, and a
        # planet known only through intelligence is never part of it.
        total_row = next(row for row in reversed(rows) if row[3])
        if readout == "Text_Day_Credits":
            self.assertEqual(int(total_row[1]), int(re.sub(r"\D", "", bar["income"])), (total_row, bar["income"]))
            self.assertTrue(all(indent == 0 for _label, _amount, indent, _gap in rows), "the faction panel is not indented")
        else:
            self.assertFalse(total_row[1].startswith("+"), "a positive planetary total has no plus sign")
            listed = rows[:rows.index(total_row)]
            indents = [indent for _label, _amount, indent, _gap in listed]
            self.assertTrue(indents[:1] == [0] and all(indent == 1 for indent in indents[1:]),
                "the planet panel's first row is flush left, the rest one step in")

    def check(self, name, width, height, campaign, **extra):
        for readout in READOUTS:
            with self.subTest(size=f"{width}x{height}", readout=readout):
                self.assert_panel(self.run_viewer(name, readout, width, height, campaign, **extra), readout)

    def test_stock_readouts_open_their_panel(self):
        for width, height in SIZES:
            self.check("stock-empire", width, height, "synthetic", seat=3, fixture="production")

    def test_spied_foreign_planet_lists_its_breakdown(self):
        # The Rebel seat owns Bothawui, whose spy network (WGUI-26/27) reaches the Underworld's Kuat.
        campaign = "Sandbox_Gateways_Rebel"
        self.run_viewer("spy-lookup", "Text_Planetary_Income", 1600, 900, campaign, dismiss=True)
        planet = next(row for row in self.report["planets"] if row["name"].casefold() == "kuat")
        bar = self.run_viewer("spied", "Text_Planetary_Income", 1600, 900, campaign, focus=planet["id"], dismiss=True)
        self.assert_panel(bar, "Text_Planetary_Income")
        self.assertTrue(bar["hover_panel"]["rows"], "a planet seen through the spy network lists its sources")

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_ROOT"), "requires the Remake mod chain")
    def test_remake_readouts_open_their_panel(self):
        workshop = pathlib.Path(os.environ["EAWR_REMAKE_MOD_ROOT"]).parent
        chain = [str(workshop / item) for item in REMAKE_CHAIN]
        for width, height in SIZES:
            self.check("remake40", width, height, "GC_Full_Web_Way_Imperial", chain=chain)

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_ROOT"), "requires Remake 4.0")
    def test_remake_missing_source_key_uses_object_text(self):
        workshop = pathlib.Path(os.environ["EAWR_REMAKE_MOD_ROOT"]).parent
        bar = self.run_viewer("remake-source", "Text_Day_Credits", 1600, 900,
                              "GC_Mini_Web_Way_Imperial", chain=[str(workshop / "1770851727")])
        labels = [row[0] for row in bar["hover_panel"]["rows"]]
        self.assertIn("Commercial Trading Hub", labels)
        self.assertNotIn("E_Trade_Hub", labels)


if __name__ == "__main__":
    unittest.main()
