"""S29: native modal input over copied observer snapshot fixtures."""
import json
import os
import pathlib
import subprocess
import tempfile
import unittest

from tests.presentation.renderer import test_viewer_galactic_command_bar_runtime as support
from tests.presentation.renderer.viewer_modal_input_driver import GALAXY_CAMERA, modal_input_script

ROOT, RUNTIME, GAME_ROOT = support.ROOT, support.RUNTIME, support.GAME_ROOT


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticBlackMarketRuntime(unittest.TestCase):
    layouts = {}

    def initial(self, fixture, seat=1):
        key = fixture, seat
        if key not in self.layouts:
            data, capture = support.GalacticCommandBarRuntime.capture(self, seat, fixture)
            self.layouts[key] = data
            menu = data["black_market_hud"]
            self.assertTrue(menu["active"])
            self.assertEqual(menu["source"], "controlled-observer-snapshot")
            self.assertEqual((menu["buyer"], menu["planet"]), (10, 101))
            self.assertTrue(capture.is_file())
            for control in menu["controls"]:
                x, y, width, height = control["hit_rect"]
                self.assertGreater(width, 0, control)
                self.assertGreater(height, 0, control)
                self.assertGreaterEqual(x, 0, control)
                self.assertGreaterEqual(y, 0, control)
                self.assertLessEqual(x + width, 1280, control)
                self.assertLessEqual(y + height, 720, control)
        return self.layouts[key]

    def native(self, fixture, actions, seat=1, held=False):
        initial = self.initial(fixture, seat)
        points = {row["name"]: [row["hit_rect"][0] + row["hit_rect"][2] / 2,
            row["hit_rect"][1] + row["hit_rect"][3] / 2]
            for row in initial["black_market_hud"]["controls"]}
        points["world"] = [100, 100]
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-weapon-menu-"))
        driver, report = directory / "input.gd", directory / "report.json"
        driver.write_text(modal_input_script(directory, actions, points, held=held, camera=GALAXY_CAMERA,
            modal="black_market_modal", close="market_close", hover_pane="BlackMarketEncyclopedia"), encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-galactic", "synthetic", "--eawr-galactic-seat", str(seat),
            "--eawr-galactic-hud-fixture", fixture, "--eawr-game-root", GAME_ROOT,
            "--eawr-galactic-paused", "yes", "--eawr-report", str(report)], cwd=ROOT,
            capture_output=True, text=True, timeout=300, check=False)
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(result.returncode, 0, data.get("failure") or result.stdout + result.stderr)
        self.assertEqual(data["map_input"]["selected"], initial["map_input"]["selected"])
        self.assertEqual(data["map_input"]["selection_invalidations"], 0)
        # TM-05: the pause comes with a speed reset (two clock orders); a fixture choice submits no campaign order.
        self.assertEqual(data["live_session"]["submitted_orders"], 2)
        self.assertTrue(data["paused"], "modal Space leaked to pause input")
        if held:
            evidence = json.loads((directory / "held.json").read_text())
            self.assertTrue(evidence["held_moved"], "held input must move before modal activation")
            self.assertTrue(evidence["camera_unchanged"], "modal must cancel held/captured camera input and not resurrect it on close")
        self.assertLessEqual(data["black_market_hud"]["rebuilds"], 2)
        return data["black_market_hud"]

    def test_owned_and_unaffordable_visible_disabled(self):
        menu = self.initial("market")["black_market_hud"]
        controls = {row["name"]: row for row in menu["controls"]}
        self.assertTrue(controls["market_00"]["enabled"])
        self.assertTrue(controls["market_01"]["owned"])
        self.assertFalse(controls["market_01"]["enabled"])
        self.assertFalse(controls["market_04"]["enabled"])
        closed = self.native("market", ["world", "market_01", "market_04", "market_close"])
        self.assertEqual(closed["choices_accepted"], 0)
        self.assertEqual(closed["closes"], 1)
        self.assertEqual((closed["buyer"], closed["planet"], closed["absence_raw"]), (0, 0, 0))

    def assert_dialog_bound(self, menu):
        labels = {row["name"]: row for row in menu["labels"]}
        for name in ("market_title00", "market_title01", "market_title02", "market_title03", "market_close"):
            self.assertTrue(labels.get(name, {}).get("text"), name + " has no text")
        controls = {row["name"]: row for row in menu["controls"]}
        badges = menu["badges"]
        self.assertEqual(len(badges), 5)
        for slot in range(5):
            button = controls["market_0%d" % slot]["hit_rect"]
            name = labels.get("market_title%02d" % (4 + 2 * slot))
            price = labels.get("market_title%02d" % (5 + 2 * slot))
            self.assertTrue(name and name["text"], "row %d has no item name" % slot)
            self.assertTrue(price and price["text"], "row %d has no price or purchased text" % slot)
            # The line sits on its row, right of the icon.
            self.assertGreater(name["rect"][0], button[0] + button[2] - 1)
            middle = name["rect"][1] + name["rect"][3] / 2
            self.assertTrue(button[1] - 4 <= middle <= button[1] + button[3] + 4, "name %d is off its row" % slot)
            # One tech badge belongs to this row and sits left of the icon.
            on_row = [b for b in badges if button[1] <= b["rect"][1] + b["rect"][3] / 2 <= button[1] + button[3]]
            self.assertEqual(len(on_row), 1, "row %d needs exactly one tech badge" % slot)
            # The fixture's tech is slot + 1; the badges are numbered by the tech modulo their count.
            self.assertEqual(on_row[0]["name"], "market_tech_level%02d" % ((slot + 1) % len(badges)))
            self.assertLess(on_row[0]["rect"][0] + on_row[0]["rect"][2], button[0] + 1)
            owned = controls["market_0%d" % slot]["owned"]
            self.assertEqual(price["color"][0] == 1.0 and price["color"][1] == 0.0, owned,
                             "only a purchased row reads red")
        self.assertTrue(controls["market_01"]["owned"])

    def test_title_headers_rows_and_tech_badges_are_bound(self):
        """WGEP-141: the title, both column headers, every row's name and price (or purchased, red) and the tech
        badges are drawn from the shell's text bones and the XML/text data, one row per button."""
        self.assert_dialog_bound(self.initial("market")["black_market_hud"])

    def bound_dialog_picture(self, seat, chain=None):
        """One fixture run with its still (kept beside the report) and the dialog checks."""
        directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-gc-black-market-picture-"))
        report, capture = directory / "report.json", directory / "capture.png"
        args = [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
                "--path", str(support.ROOT / "apps/viewer/project"), "--", "--eawr-galactic", "synthetic",
                "--eawr-game-root", support.GAME_ROOT, "--eawr-galactic-seat", str(seat),
                "--eawr-galactic-paused", "yes", "--eawr-report", str(report), "--eawr-capture", str(capture),
                "--eawr-galactic-hud-fixture", "market"]
        if chain:
            args += ["--eawr-mod-root", ";".join(str(path) for path in chain)]
        result = subprocess.run(args, cwd=support.ROOT, capture_output=True, text=True, timeout=600, check=False)
        self.assertTrue(report.is_file(), result.stdout + result.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(result.returncode, 0, data.get("failure") or result.stdout + result.stderr)
        self.assertTrue(capture.is_file())
        self.assertTrue(data["black_market_hud"]["active"])
        self.assert_dialog_bound(data["black_market_hud"])

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_ROOT"), "requires a mod host (--NeedsMod)")
    def test_remake_stack_binds_the_same_dialog(self):
        """The Remake 4.0 stack authors the same shell, items and text keys: the dialog binds the same way."""
        remake = pathlib.Path(os.environ["EAWR_REMAKE_MOD_ROOT"])
        chain = [remake.parent / "3229239424", remake.parent / "2794270450", remake]
        if not all(path.is_dir() for path in chain):
            self.skipTest("requires Remake 4.0, Holdouts and French Fried Taters")
        self.bound_dialog_picture(1, chain)

    def test_fractional_display_admission_copies_exact_price(self):
        initial = self.initial("market-fractional")["black_market_hud"]
        row = next(row for row in initial["controls"] if row["name"] == "market_00")
        self.assertTrue(row["enabled"])
        accepted = self.native("market-fractional", ["market_00"])
        self.assertEqual(accepted["accepted_price_raw"], row["price_raw"])
        self.assertEqual((accepted["accepted_buyer"], accepted["accepted_planet"], accepted["accepted_index"]), (10, 101, 0))
        self.assertFalse(accepted["active"])
        self.assertEqual((accepted["buyer"], accepted["planet"], accepted["absence_raw"]), (0, 0, 0))

    def test_slot_collision_keeps_original_prepared_index(self):
        initial = self.initial("market-overflow")["black_market_hud"]
        self.assertEqual(initial["omitted"], 2)
        row = next(row for row in initial["controls"] if row["name"] == "market_00")
        self.assertEqual((row["index"], row["item"]), (0, 2))
        accepted = self.native("market-overflow", ["market_00"])
        self.assertEqual((accepted["accepted_index"], accepted["accepted_item"]), (0, 2))

    def test_local_human_seat_and_foreign_buyer_filter(self):
        menu = self.initial("market", seat=2)["black_market_hud"]
        self.assertTrue(menu["active"])
        data, _ = support.GalacticCommandBarRuntime.capture(self, 1, "market-foreign")
        self.assertFalse(data["black_market_hud"]["active"])

    def test_encyclopedia_authored_text_and_three_slots(self):
        menu = self.native("market", ["hover_market_00"])
        self.assertTrue(menu["encyclopedia_active"])
        self.assertEqual(menu["encyclopedia_item"], 1)
        self.assertTrue(menu["encyclopedia_title"])
        self.assertTrue(menu["encyclopedia_body"])
        self.assertEqual(len(menu["encyclopedia_units"]), 3)
        self.assertTrue(menu["encyclopedia_units"][0])
        self.assertEqual(menu["encyclopedia_units"][1:], ["", ""])

    def test_modal_cancels_held_keyboard_and_pointer_input(self):
        closed = self.native("market", [], held=True)
        self.assertEqual(closed["closes"], 1)
        self.assertEqual(closed["choices_accepted"], 0)


if __name__ == "__main__":
    unittest.main()
