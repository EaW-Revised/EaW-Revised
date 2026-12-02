"""Two real viewers play one vanilla Galactic Conquest LAN game until the first pre-battle autosave exists (#8890 control fixture).

Rig only; the 2-player twin of test_galactic_make_three_human_save_runtime.py (same maker, two viewers). Enable with
EAWR_JOB_MAKE_THREE=1. The save is a private fixture, never committed.
"""
import os
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_galactic_make_three_human_save_runtime as maker  # noqa: E402
import test_lan_lobby as lobby  # noqa: E402


@unittest.skipUnless(lobby.RUNTIME and lobby.GAME_ROOT and os.environ.get("EAWR_JOB_MAKE_THREE"),
                     "rig-only fixture maker: set EAWR_JOB_MAKE_THREE=1 with the rig's viewer runtime environment")
class MakeTwoHumanSave(unittest.TestCase):
    def test_two_viewers_write_a_same_build_two_human_save(self):
        os.environ["EAWR_MAKE_PEERS"] = "2"
        maker.MakeThreeHumanSave.test_three_viewers_write_a_same_build_three_human_save(self)


if __name__ == "__main__":
    unittest.main()
