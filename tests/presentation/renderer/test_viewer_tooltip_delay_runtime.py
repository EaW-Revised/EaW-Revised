"""#9082/#9080 (sweep G11): the menu mount sets Godot's tooltip delay from the effective GameConstants Tooltip_Delay.

Stock FoC authors 330 ms; a mod overlay's value replaces it; an absent tag keeps the GHUD-S89 constants reset (500 ms).
The viewer prints the value it read and the project setting read back after setting it.
"""
import os
import pathlib
import re
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parents[3]
RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")
STARTUP = re.compile(r"EAWR startup tooltip delay: Tooltip_Delay (-?\d+) ms, applied (\d+) ms")
LINE = re.compile(r"EAWR tooltip delay: Tooltip_Delay (-?\d+) ms, gui/timers/tooltip_delay_sec ([0-9.eE+-]+)")


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires GPU viewer and installed FoC")
class ViewerTooltipDelayRuntime(unittest.TestCase):
    def run_setup(self, directory, extra=(), enabled=True):
        settings = directory / "settings.cfg"
        settings.write_text(f"eawr-settings 1\ngameplay.delay_tooltips={int(enabled)}\n", encoding="utf-8")
        capture = directory / "setup.png"
        result = subprocess.run([
            os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(ROOT / "apps/viewer/project"), "--", "--eawr-skirmish-setup",
            # The layout test is a fixture run that ends on its own after its captures (an interactive setup never quits).
            "--eawr-setup-test", "--eawr-setup-layout-test",
            "--eawr-game-root", GAME_ROOT, "--eawr-settings-file", str(settings), "--eawr-capture", str(capture), "--eawr-font-cache",
            os.environ.get("EAWR_FONT_CACHE", str(ROOT / "out/fonts")), "--eawr-audio", "off", *extra],
            cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=240, check=False)
        (directory / "viewer.log").write_text(result.stdout, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout[-6000:])
        match = LINE.search(result.stdout)
        self.assertIsNotNone(match, result.stdout[-6000:])
        return int(match.group(1)), float(match.group(2))

    def test_options_startup_reads_effective_constant(self):
        for value, enabled, expected in ((None, True, 330), ("1250", True, 1250), ("1250", False, 0)):
            with self.subTest(value=value, enabled=enabled), tempfile.TemporaryDirectory(prefix="eawr-options-delay-") as temporary:
                directory = pathlib.Path(temporary)
                settings = directory / "settings.cfg"
                settings.write_text(f"eawr-settings 1\ngameplay.delay_tooltips={int(enabled)}\n", encoding="utf-8")
                extra = [] if value is None else self.mod_with(directory, value)
                result = subprocess.run([
                    os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
                    "--path", str(ROOT / "apps/viewer/project"), "--", "--eawr-options",
                    "--eawr-options-page", "gameplay", "--eawr-options-do", "snapshot:",
                    "--eawr-game-root", GAME_ROOT, "--eawr-settings-file", str(settings),
                    "--eawr-report", str(directory / "report.json"), "--eawr-audio", "off", *extra],
                    cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=240, check=False)
                self.assertEqual(result.returncode, 0, result.stdout[-6000:])
                match = STARTUP.search(result.stdout)
                self.assertIsNotNone(match, result.stdout[-6000:])
                self.assertEqual(int(match.group(1)), 330 if value is None else int(value))
                self.assertEqual(int(match.group(2)), expected)

    def test_front_end_reads_modded_constant_before_options(self):
        with tempfile.TemporaryDirectory(prefix="eawr-front-end-delay-") as temporary:
            directory = pathlib.Path(temporary)
            settings = directory / "settings.cfg"
            settings.write_text("eawr-settings 1\ngameplay.delay_tooltips=1\n", encoding="utf-8")
            extra = self.mod_with(directory, "1250")
            result = subprocess.run([
                os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
                "--path", str(ROOT / "apps/viewer/project"), "--", "--eawr-front-end",
                "--eawr-front-end-test-quit-open", "--eawr-game-root", GAME_ROOT,
                "--eawr-settings-file", str(settings), "--eawr-capture", str(directory / "front.png"),
                "--eawr-audio", "off", *extra], cwd=ROOT, text=True, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, timeout=600, check=False)
            self.assertEqual(result.returncode, 0, result.stdout[-6000:])
            match = STARTUP.search(result.stdout)
            self.assertIsNotNone(match, result.stdout[-6000:])
            self.assertEqual((int(match.group(1)), int(match.group(2))), (1250, 1250))

    def test_disabled_is_immediate(self):
        with tempfile.TemporaryDirectory(prefix="eawr-tooltip-delay-") as temporary:
            self.assertEqual(self.run_setup(pathlib.Path(temporary), enabled=False), (330, 0.0))

    def mod_with(self, directory, value):
        from tools.inventory.corpus import Corpus
        source = Corpus(GAME_ROOT).read_effective("foc", "data/xml/gameconstants.xml").data
        xml = directory / "mod" / "Data" / "XML"
        xml.mkdir(parents=True)
        (xml.parent / "MegaFiles.xml").write_text("<Mega_Files><File>Absent.meg</File></Mega_Files>", encoding="utf-8")
        constants = ET.fromstring(source)
        for node in constants.findall("Tooltip_Delay"):
            constants.remove(node)
        if value is not None:
            ET.SubElement(constants, "Tooltip_Delay").text = value
        (xml / "GameConstants.xml").write_bytes(ET.tostring(constants, encoding="utf-8"))
        return ["--eawr-mod-root", str(directory / "mod")]

    def test_stock_modded_and_absent(self):
        cases = (("stock", None, 330), ("modded", "1250", 1250), ("absent", None, 500))
        for name, value, expected in cases:
            with self.subTest(case=name), tempfile.TemporaryDirectory(prefix="eawr-tooltip-delay-") as temporary:
                directory = pathlib.Path(temporary)
                extra = [] if name == "stock" else self.mod_with(directory, value)
                delay_ms, seconds = self.run_setup(directory, extra)
                self.assertEqual(delay_ms, expected)
                self.assertAlmostEqual(seconds, expected / 1000.0, places=6)


if __name__ == "__main__":
    unittest.main()
