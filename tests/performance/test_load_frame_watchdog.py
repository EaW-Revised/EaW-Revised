"""The watchdog must catch stalls and refuse incomplete evidence."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from tools.performance.load_frame_watchdog import check


def row(frame, wall, loading, ready=0):
    return {"frame": str(frame), "wall_ms": str(wall), "loading": str(loading), "ready": str(ready)}


class LoadFrameWatchdogTests(unittest.TestCase):
    def test_complete_load_within_budget(self):
        self.assertEqual(check([row(0, 12, 0), row(1, 25, 1), row(2, 100, 1, 1)]), (100, 2, 2))

    def test_final_interval_is_not_lost_when_ready_appears(self):
        with self.assertRaisesRegex(ValueError, "frame 2.*101"):
            check([row(0, 12, 0), row(1, 25, 1), row(2, 101, 1, 1)])

    def test_interval_before_screen_first_appears_is_included(self):
        with self.assertRaisesRegex(ValueError, "frame 1.*150"):
            check([row(0, 12, 0), row(1, 150, 1), row(2, 16, 1, 1)])

    def test_no_ready_or_no_loading_is_not_a_pass(self):
        for rows in ([row(0, 12, 0)], [row(0, 12, 1), row(1, 12, 0)]):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                check(rows)

    def test_invalid_or_nonfinite_samples_are_rejected(self):
        for rows in ([row(0, "nan", 1), row(1, 1, 1, 1)],
                     [row(0, 1, 1), row(2, 1, 1, 1)],
                     [row(0, 1, 0, 1)]):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                check(rows)


@unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
                     "requires an exclusive viewer GPU rig and installed FoC")
class LoadFrameWatchdogRuntime(unittest.TestCase):
    def test_skirmish_load_returns_to_main_loop_within_budget(self):
        root = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory(prefix="eawr-load-frame-watchdog-") as temporary:
            output = Path(temporary)
            trace = output / "load.csv"
            args = [os.environ["EAWR_GODOT_EXECUTABLE"], "--render-thread", "separate", "--max-fps", "60",
                    "--resolution", "1600x900", "--path", str(root / "apps/viewer/project"), "--script",
                    str(root / "tests/performance/load_frame_observer.gd"), "--",
                    "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"], "--eawr-skirmish-setup",
                    "--eawr-setup-test", "--eawr-live-begin", "manual", "--eawr-live-ai", "on",
                    "--eawr-live-ticks", "1200", "--eawr-diagnostic-max-fps", "60", "--eawr-perf-trace",
                    str(trace), "--eawr-report", str(output / "report.json"),
                    f"--bench-output={output}", "--bench-label=load"]
            mod_root = os.environ.get("EAWR_LOAD_WATCHDOG_MOD_ROOT")
            if mod_root:
                args.extend(("--eawr-mod-root", mod_root))
            result = subprocess.run(args, cwd=root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, timeout=1800, check=False)
            self.assertEqual(result.returncode, 0, result.stdout[-6000:])
            import csv
            with (output / "load.process-frames.csv").open(encoding="utf-8-sig", newline="") as stream:
                maximum, frame, count = check(list(csv.DictReader(stream)))
            print(f"load watchdog: {count} frames, max {maximum:.3f} ms at frame {frame}")
