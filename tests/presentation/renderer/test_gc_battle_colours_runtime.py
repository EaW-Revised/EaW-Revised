"""Lit one-viewer co-op battle captures for GC participant colours."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")

DRIVER = '''extends SceneTree
var battle_frames := 0
var early_path := %s
func _initialize(): call_deferred("start")
func start():
    var scene = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(scene)
    current_scene = scene
    RenderingServer.frame_post_draw.connect(drawn)
func drawn():
    if root.find_child("CampaignSpaceBattleReady", true, false) == null: return
    battle_frames += 1
    if battle_frames == 30 and early_path != "":
        root.get_texture().get_image().save_png(early_path)
    if battle_frames == 120:
        RenderingServer.frame_post_draw.disconnect(drawn)
        root.get_texture().get_image().save_png(%s)
        call_deferred("finish")
func finish():
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
'''


def distance(a, b):
    return sum(abs(x - y) for x, y in zip(a, b))


@unittest.skipUnless(RUNTIME and GAME_ROOT and os.environ.get("EAWR_GODOT_EXECUTABLE"),
                     "requires installed game and GPU viewer")
class GcBattleColoursRuntime(unittest.TestCase):
    def run_case(self, directory, label, mode, toggle=None, seat=None, full=False):
        case = directory / label
        case.mkdir()
        settings = case / "settings.cfg"
        settings.write_text(f"eawr-settings 1\ngameplay.gc_battle_colours={mode}\n", encoding="utf-8")
        capture, early, report, driver = case / "battle.png", case / "early.png", case / "report.json", case / "driver.gd"
        driver.write_text(DRIVER % (json.dumps(early.as_posix() if toggle else ""), json.dumps(capture.as_posix())),
                          encoding="utf-8")
        environment = dict(os.environ)
        environment.pop("EAWR_GC_COLOURS_TOGGLE", None)
        environment["EAWR_GC_COLOURS_FOLLOW_MATE"] = "1"  # frame the team mate's ship in the stills
        if toggle:
            environment["EAWR_GC_COLOURS_TOGGLE"] = toggle
        result = subprocess.run([
            os.environ["EAWR_GODOT_EXECUTABLE"], "--render-thread", "separate", "--resolution", "1280x720",
            "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-game-root", GAME_ROOT, "--eawr-galactic", "Sandbox_Equal_Footing_Underworld",
            "--eawr-galactic-coop-preview", "yes", "--eawr-galactic-battle", "synthetic",
            "--eawr-galactic-battle-frames", "3600", "--eawr-settings-file", str(settings),
            "--eawr-lighting", "sh", "--eawr-shadows", "on", "--eawr-environment", "map",
            "--eawr-report", str(report), "--eawr-audio", "off"]
            + (["--eawr-galactic-seat", str(seat)] if seat else []), cwd=ROOT, env=environment,
            capture_output=True, text=True, timeout=600, check=False)
        (case / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue(capture.is_file(), result.stdout + result.stderr)
        self.assertIn("EAWR handoff phase: tactical-ready", result.stdout + result.stderr)
        campaign = json.loads(report.read_text(encoding="utf-8"))
        live = json.loads((case / "tactical.json").read_text(encoding="utf-8"))["live_session"]
        owner = campaign["local"]["player"]
        mine = {row["entity"]: tuple(row["rgb"]) for row in live["rendered_colours"] if row["player"] == owner}
        others = {row["entity"]: tuple(row["rgb"]) for row in live["rendered_colours"] if row["player"] != owner}
        before = {row["entity"]: tuple(row["rgb"]) for row in live.get("colours_before_toggle", [])
                  if row["entity"] in mine}
        print(f"GC colour capture {label}: {capture}" + (f" early {early}" if toggle else ""))
        if full:
            return campaign, live
        return mine, others, before

    def test_coop_colours(self):
        directory = Path(tempfile.mkdtemp(prefix="eawr-gc-colours-"))
        off, off_other, _ = self.run_case(directory, "setting_off", 0)
        on, on_other, _ = self.run_case(directory, "setting_on", 1)
        flip_on, flip_on_other, flip_on_before = self.run_case(directory, "toggle_on", 0, toggle="60:1")
        flip_off, flip_off_other, flip_off_before = self.run_case(directory, "toggle_off", 1, toggle="60:0")
        self.assertGreaterEqual(len(off), 2, off)
        # #8822 (owner rule 11-28): the viewer's own co-op side is tinted at DEFAULT settings, whatever the participant-colours
        # setting says: the side's #1 takes the faction's coloured main colour, the mate the next colour in its order.
        self.assertGreaterEqual(len(set(off.values())), 2, off)
        for label, rows in (("setting on", on), ("toggle on", flip_on), ("toggle off", flip_off)):
            self.assertEqual(rows, off, label)
        self.assertEqual(flip_on_before, off)
        self.assertEqual(flip_off_before, off)
        # The opponent keeps its faction look in every case.
        for rows in (on_other, flip_on_other, flip_off_other):
            self.assertEqual(rows, off_other)

    def test_main_player_same_from_both_seats(self):
        # GCC-08 (owner decision 11-25, legacy #8359): the main colour goes to #1 of the faction's lobby slot, the same on
        # every peer: the co-op battle seen from the first and from the second human seat renders identical colours.
        directory = Path(tempfile.mkdtemp(prefix="eawr-gc-main-"))
        campaign, first = self.run_case(directory, "seat_first", 1, full=True)
        owner = campaign["local"]["player"]
        own_seats = sorted(row["seat"] for row in first["gc_colour_seats"]
                           if row["player"] == owner and row["side"] != 0)
        self.assertGreaterEqual(len(own_seats), 2, first["gc_colour_seats"])
        # #8872: the report names the BATTLE side and this viewer's own side, so a look check reads one viewer's colours.
        own_rows = [row for row in first["gc_colour_seats"] if row["player"] == owner and row["side"] == row["view_side"]]
        self.assertGreaterEqual(len(own_rows), 2, first["gc_colour_seats"])
        self.assertTrue(all(row["has_colour"] and row["rgb"] for row in own_rows), own_rows)
        _, second = self.run_case(directory, "seat_second", 1, seat=own_seats[1], full=True)

        def by_seat(live):
            rows = {}
            for row in live["rendered_colours"]:
                if row["player"] == owner and row["controller_seat"] in own_seats[:2]:
                    rows.setdefault(row["controller_seat"], set()).add(tuple(row["rgb"]))
            return rows

        a, b = by_seat(first), by_seat(second)
        self.assertEqual(set(a), set(own_seats[:2]), first["rendered_colours"])
        self.assertEqual(a, b)  # the same colours on both screens
        self.assertTrue(all(len(colours) == 1 for colours in a.values()), a)
        self.assertNotEqual(a[own_seats[0]], a[own_seats[1]])  # #1 main, #2 a mate shade, whichever seat is local


if __name__ == "__main__":
    unittest.main()
