"""The live units' emitters are the same whether their assets are prepared beside the ships or after them.

`--eawr-emitters-ahead off` prepares them after the last ship, `on` (the default) beside the compose. Each case starts the
same skirmish twice from the setup screen (its battle loads in steps, as a player's does; a battle named on the command line
loads in one go and never prepares anything beside the ships), and compares what the preparation made (the digest covers the
systems, their prewarm order, the model frames, the bindings, the clips and the textures), what the first ticks started from
it, the state hash of every tick and a save made at the first one.

Opt-in: EAWR_GODOT_VIEWER_RUNTIME_TEST, EAWR_GODOT_EXECUTABLE and EAWR_EAW_GAME_ROOT for the stock case, with
EAWR_REMAKE_MOD_CHAIN (mod folders, separated by `;`) for the Remake, and EAWR_MOD_ROOT_1125571106 or that workshop folder
beside EAWR_REMAKE_MOD_ROOT for Thrawn's Revenge. The cases that check the comparison itself run everywhere.
"""

import json
import os
import pathlib
import re
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
TICKS = 60
TR_ID = "1125571106"
ASSETS = re.compile(r"^EAWR emitter assets: (.*)$", re.MULTILINE)
PREPARATION = re.compile(r"^EAWR emitter preparation: (beside|after) the ships", re.MULTILINE)
# Times of the run, not of its result.
CLOCKS = re.compile(r"(^|_)(ms|milliseconds|timings?)$")
# The backend's pool of retired draws: it expires by rendered frame, so its counts follow the frame rate.
FRAME_BOUND = {"backend_reuse"}


def thrawns_revenge():
    """The mod's folder, or None on a host without it."""
    named, remake = os.environ.get("EAWR_MOD_ROOT_" + TR_ID), os.environ.get("EAWR_REMAKE_MOD_ROOT")
    folder = pathlib.Path(named) if named else pathlib.Path(remake).parent / TR_ID if remake else None
    return folder if folder and folder.is_dir() else None


def without_clocks(value):
    if isinstance(value, dict):
        return {key: without_clocks(entry) for key, entry in value.items()
                if key not in FRAME_BOUND and not CLOCKS.search(key)}
    if isinstance(value, list):
        return [without_clocks(entry) for entry in value]
    return value


def prepared(log):
    """(when the preparation ran, what it made): exactly one line of each per load."""
    when, made = PREPARATION.findall(log), ASSETS.findall(log)
    if len(when) != 1 or len(made) != 1:
        raise AssertionError(f"expected one emitter preparation, found {when} and {made}")
    fields = dict(field.split("=", 1) for field in made[0].split())
    fields.pop("cpu_ms")
    return when[0], fields


class Comparison(unittest.TestCase):
    LOG = ("EAWR emitter preparation: beside the ships, wait_ms=0.25\n"
           "EAWR emitter assets: digest=ab12 models=3 systems=4 cpu_ms=17.5\n")

    def test_reads_one_preparation(self):
        self.assertEqual(prepared(self.LOG), ("beside", {"digest": "ab12", "models": "3", "systems": "4"}))

    def test_refuses_a_missing_or_second_preparation(self):
        for log in ("", self.LOG * 2, self.LOG.splitlines()[0]):
            with self.assertRaises(AssertionError):
                prepared(log)

    def test_only_clocks_and_the_draw_pool_are_dropped(self):
        self.assertEqual(without_clocks({"cpu_ms": 1, "backend_reuse": {"hits": 5}, "systems": 2, "rows": [{"prepare_ms": 3, "terms": 4}]}),
                         {"systems": 2, "rows": [{"terms": 4}]})


@unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
                     "set EAWR_GODOT_VIEWER_RUNTIME_TEST, EAWR_GODOT_EXECUTABLE and EAWR_EAW_GAME_ROOT")
class EmittersAhead(unittest.TestCase):
    def start(self, directory, switch, chain, map_name):
        report, hashes, save = (directory / f"{switch}{end}" for end in (".json", ".hashes.csv", ".eawr-ckp"))
        completed = subprocess.run([
            os.environ["EAWR_GODOT_EXECUTABLE"], "--render-thread", "separate", "--resolution", "1280x720",
            "--path", str(ROOT / "apps/viewer/project"), "--", "--eawr-skirmish-setup", "--eawr-setup-test",
            "--eawr-load-bench-map", map_name, "--eawr-load-bench-starts", "1",
            "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"], *(("--eawr-mod-root", chain) if chain else ()),
            "--eawr-emitters-ahead", switch, "--eawr-skirmish-seed", "4645", "--eawr-live-ticks", str(TICKS),
            "--eawr-live-ai", "on", "--eawr-audio", "off", "--eawr-lighting", "sh", "--eawr-environment", "map",
            "--eawr-shadows", "on", "--eawr-report", str(report), "--eawr-capture", str(directory / f"{switch}.png"),
            "--eawr-live-hashes", str(hashes), "--eawr-live-save-at", f"1:{save}"],
            cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace",
            timeout=600, check=False)
        self.assertEqual(completed.returncode, 0, completed.stdout[-4000:])
        return *prepared(completed.stdout), json.loads(report.read_text(encoding="utf-8")), hashes.read_bytes(), save.read_bytes()

    def compare(self, map_name, chain=None):
        with tempfile.TemporaryDirectory(prefix="eawr-emitters-ahead-") as temporary:
            runs = {switch: self.start(pathlib.Path(temporary), switch, chain, map_name) for switch in ("off", "on")}
        (before, made_off, off, hashes_off, save_off), (beside, made_on, on, hashes_on, save_on) = runs["off"], runs["on"]
        self.assertEqual((before, beside), ("after", "beside"))
        self.assertGreater(int(made_on["systems"]), 0)
        self.assertEqual(made_off, made_on)
        self.assertTrue(off["unit_emitters"]["started"])
        self.assertEqual(without_clocks(off["unit_emitters"]), without_clocks(on["unit_emitters"]))
        self.assertGreater(len(hashes_off.splitlines()), TICKS)
        self.assertEqual(hashes_off, hashes_on)
        self.assertEqual(save_off, save_on)

    def test_stock(self):
        self.compare("data/art/maps/_mp_space_coruscant.ted")

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_CHAIN"), "requires the Remake mod chain")
    def test_remake(self):
        self.compare("data/art/maps/yavin.ted", os.environ["EAWR_REMAKE_MOD_CHAIN"])

    @unittest.skipUnless(thrawns_revenge(), "requires Thrawn's Revenge (EAWR_MOD_ROOT_1125571106, or beside the Remake mod)")
    def test_thrawns_revenge(self):
        self.compare("data/art/maps/_mp_space_atravis_madness.ted", str(thrawns_revenge()))


if __name__ == "__main__":
    unittest.main()
