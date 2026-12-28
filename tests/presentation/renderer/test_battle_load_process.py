"""The per-battle evidence copy of the battle-load benchmark, against a stand-in for the viewer."""

import json
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

if __package__:
    from . import battle_load_process
else:
    import battle_load_process

# Prints the setup-return line, then stays up until the test has finished its report.
VIEWER = """
import pathlib, sys, time
print("EAWR skirmish setup returned", flush=True)
while not pathlib.Path(sys.argv[1]).exists():
    time.sleep(0.02)
"""
REPORT = json.dumps({"live_session": {"headless_hashes_equal": True}}).encode()


class BattleEvidence(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.report = self.root / "report.json"

    def test_report_is_copied_only_once_it_is_complete(self):
        capture, hashes, replay = [self.root / name for name in ("capture.png", "hashes.csv", "session.eawr-replay")]
        for path in (self.root / "capture.battle.png", hashes, replay):
            path.write_bytes(path.name.encode())
        done = self.root / "done"
        self.report.write_bytes(b"")  # the viewer has truncated it for the rewrite
        states = [REPORT[:20], REPORT]
        samples = []
        sleep = time.sleep

        def working_set(pid):
            samples.append(pid)
            return 1

        def step(seconds):
            # From the return line on, every pause of the harness lets the viewer write one more state.
            if samples and states:
                self.report.write_bytes(states.pop(0))
            elif len(samples) == 2:
                done.touch()
            sleep(seconds)

        with patch.object(battle_load_process, "working_set", working_set), \
                patch.object(battle_load_process.time, "sleep", step):
            completed, memory, battles = battle_load_process.run_battles(
                [sys.executable, "-c", VIEWER, str(done)], self.root, self.report, capture, hashes, replay, timeout=60)
        self.assertEqual(completed.returncode, 0)
        self.assertEqual(memory, [{"battle": 1, "working_set_bytes": 1, "settled_working_set_bytes": 1}])
        self.assertEqual(len(battles), 1)
        self.assertEqual(Path(battles[0]["report"]).read_bytes(), REPORT)
        self.assertEqual(Path(battles[0]["capture"]).read_bytes(), b"capture.battle.png")
        self.assertEqual(Path(battles[0]["hashes"]).read_bytes(), b"hashes.csv")
        self.assertEqual(Path(battles[0]["replay"]).read_bytes(), b"session.eawr-replay")

    def test_a_report_that_stays_incomplete_is_an_error_that_names_it(self):
        self.report.write_bytes(REPORT[:20])
        with self.assertRaisesRegex(RuntimeError, r"report\.json is still no complete JSON after 0 s \(20 bytes\)"):
            battle_load_process.complete_report(self.report, timeout=0)


if __name__ == "__main__":
    unittest.main()
