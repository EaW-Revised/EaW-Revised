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
var battle_started := 0
func _initialize(): call_deferred("start")
func start():
    var scene = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(scene)
    current_scene = scene
    RenderingServer.frame_post_draw.connect(drawn)
func drawn():
    if root.find_child("CampaignSpaceBattleReady", true, false) == null: return
    battle_frames += 1
    if battle_started == 0: battle_started = Time.get_ticks_msec()
    if battle_frames == 30 and early_path != "":
        root.get_texture().get_image().save_png(early_path)
    # The toggle is scheduled in simulation ticks, not rendered frames. Give the
    # real-time battle time to reach it even on a fast GPU; the report below
    # still asserts that the toggle actually ran.
    if battle_frames >= 120 and (early_path == "" or Time.get_ticks_msec() - battle_started >= 10000):
        RenderingServer.frame_post_draw.disconnect(drawn)
        root.get_texture().get_image().save_png(%s)
        call_deferred("finish")
func finish():
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit()
'''


def distance(a, b):
    return sum(abs(x - y) for x, y in zip(a, b))


def lab(rgb):
    """sRGB (0-255) to CIELAB, D65: the colour space of docs/ui/gc-mate-colours.md."""
    def linear(channel):
        value = channel / 255.0
        return value / 12.92 if value <= 0.04045 else ((value + 0.055) / 1.055) ** 2.4
    r, g, b = (linear(channel) for channel in rgb)
    x = (0.4124564 * r + 0.3575761 * g + 0.1804375 * b) / 0.95047
    y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b
    z = (0.0193339 * r + 0.1191920 * g + 0.9503041 * b) / 1.08883

    def f(t):
        return t ** (1 / 3) if t > 216 / 24389 else (24389 / 27 * t + 16) / 116
    return 116 * f(y) - 16, 500 * (f(x) - f(y)), 200 * (f(y) - f(z))


def delta_e(a, b):
    return sum((p - q) ** 2 for p, q in zip(lab(a), lab(b))) ** 0.5


# gc_mate_min_delta_e of include/eawr/presentation/ui/gc_battle_colours.hpp: two humans of one faction are at least this far apart.
MATE_MIN_DELTA_E = 40.0
STOCK_CAMPAIGN = "Sandbox_Equal_Footing_Underworld"
RAW_CAMPAIGN = "Sandbox_The_Clone_Wars_Empire"  # Republic at War (workshop item 1129810972), the Republic side; its multiplayer entries need a LAN seat


def raw_mod_root():
    """Republic at War beside the Remake mod in the host's workshop folder, or EAWR_GC_COLOURS_MOD_ROOT; None when absent."""
    explicit = os.environ.get("EAWR_GC_COLOURS_MOD_ROOT")
    if explicit:
        return explicit
    remake = os.environ.get("EAWR_REMAKE_MOD_ROOT")
    candidate = Path(remake).parent / "1129810972" if remake else None
    return str(candidate) if candidate and candidate.is_dir() else None


@unittest.skipUnless(RUNTIME and GAME_ROOT and os.environ.get("EAWR_GODOT_EXECUTABLE"),
                     "requires installed game and GPU viewer")
class GcBattleColoursRuntime(unittest.TestCase):
    def run_case(self, directory, label, mode, toggle=None, seat=None, full=False, campaign=STOCK_CAMPAIGN, mod_root=None):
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
            "--eawr-game-root", GAME_ROOT, "--eawr-galactic", campaign,
            "--eawr-galactic-coop-preview", "yes", "--eawr-galactic-battle", "synthetic",
            "--eawr-galactic-battle-frames", "3600", "--eawr-settings-file", str(settings),
            "--eawr-lighting", "sh", "--eawr-shadows", "on", "--eawr-environment", "map",
            "--eawr-report", str(report), "--eawr-audio", "off"]
            + (["--eawr-galactic-seat", str(seat)] if seat else []) + (["--eawr-mod-root", mod_root] if mod_root else []), cwd=ROOT, env=environment,
            capture_output=True, text=True, timeout=600, check=False)
        (case / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue(capture.is_file(), result.stdout + result.stderr)
        self.assertIn("EAWR handoff phase: tactical-ready", result.stdout + result.stderr)
        campaign = json.loads(report.read_text(encoding="utf-8"))
        live = json.loads((case / "tactical.json").read_text(encoding="utf-8"))["live_session"]
        if toggle:
            self.assertGreaterEqual(live["presented_tick"], int(toggle.split(":", 1)[0]), live["presented_tick"])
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
        self.check_main_player_both_seats("eawr-gc-main-")

    def test_raw_republic_mates_apart(self):
        # Owner 12-02: two humans on the Republic (Republic at War, Color = No_Colorization_Color = pure red) are not two reds.
        root = raw_mod_root()
        if not root:
            self.skipTest("Republic at War (workshop item 1129810972) is not on this host")
        self.check_main_player_both_seats("eawr-gc-raw-", campaign=RAW_CAMPAIGN, mod_root=root)

    def check_main_player_both_seats(self, prefix, campaign=STOCK_CAMPAIGN, mod_root=None):
        # GCC-08 (owner decision 11-25, legacy #8359): the main colour goes to #1 of the faction's lobby slot, the same on
        # every peer: the co-op battle seen from the first and from the second human seat renders identical colours.
        directory = Path(tempfile.mkdtemp(prefix=prefix))
        report, first = self.run_case(directory, "seat_first", 1, full=True, campaign=campaign, mod_root=mod_root)
        owner = report["local"]["player"]
        own_seats = sorted(row["seat"] for row in first["gc_colour_seats"]
                           if row["player"] == owner and row["side"] != 0)
        self.assertGreaterEqual(len(own_seats), 2, first["gc_colour_seats"])
        # #8872: the report names the BATTLE side and this viewer's own side, so a look check reads one viewer's colours.
        own_rows = [row for row in first["gc_colour_seats"] if row["player"] == owner and row["side"] == row["view_side"]]
        self.assertGreaterEqual(len(own_rows), 2, first["gc_colour_seats"])
        self.assertTrue(all(row["has_colour"] and row["rgb"] for row in own_rows), own_rows)
        _, second = self.run_case(directory, "seat_second", 1, seat=own_seats[1], full=True, campaign=campaign, mod_root=mod_root)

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
        self.assertNotEqual(a[own_seats[0]], a[own_seats[1]])  # #1 main, #2 a mate colour, whichever seat is local
        # Owner 12-02: two humans of one faction are as distinct as two lobby colours, not a faint shade of one colour.
        (first_colour,), (second_colour,) = a[own_seats[0]], a[own_seats[1]]
        self.assertGreaterEqual(delta_e(first_colour, second_colour), MATE_MIN_DELTA_E, (first_colour, second_colour))


if __name__ == "__main__":
    unittest.main()
