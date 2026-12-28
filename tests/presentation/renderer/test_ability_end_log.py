"""AB-51: the live view logs one line per ability that went off, with the unit, the ability, the tick and the cause."""

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / "apps/viewer/src"
sys.path.insert(0, str(ROOT / "tools"))
from native_cpp_fixture import compile_fixture, select_toolchain  # noqa: E402

FIXTURE = r"""
#include "ability_end_log.hpp"
#include <cstdlib>
using namespace eawr;
namespace end_log = presentation::godot_backend::ability_end_log;
namespace tactical = sim::tactical;

// The simulation library is not linked here; the names themselves are checked in tests/replay.
namespace eawr::sim::tactical {
std::string_view to_string(AbilityKind) noexcept { return "DEFEND"; }
std::string_view to_string(AbilityEndCause) noexcept { return "shield_depleted"; }
}

static void check(bool ok) { if (!ok) std::exit(1); }

int main() {
    tactical::AbilityStatus status;
    status.kind = tactical::AbilityKind::defend;
    check(!end_log::fresh(status, 0));                      // never ended
    status.started_tick = 40;
    status.ended = {tactical::AbilityEndCause::shield_depleted, 99};
    check(end_log::fresh(status, 98) && end_log::fresh(status, 99));  // the end of tick 99 is in the snapshot of 100 ticks
    check(!end_log::fresh(status, 100));                    // logged with that snapshot, not again
    check(end_log::line(7, "Calamari_Cruiser", status)
        == "EAWR ability end tick=99 unit=7 type=Calamari_Cruiser ability=DEFEND cause=shield_depleted started=40");
    check(end_log::line(7, "", status) == "EAWR ability end tick=99 unit=7 ability=DEFEND cause=shield_depleted started=40");
    return 0;
}
"""


class AbilityEndLog(unittest.TestCase):
    def test_each_end_is_logged_once_with_its_cause(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest("No native C++20 fixture compiler")
        with tempfile.TemporaryDirectory(prefix="eawr-ability-end-log-") as temp:
            directory = Path(temp)
            cpp = directory / "fixture.cpp"
            executable = directory / ("fixture.exe" if os.name == "nt" else "fixture")
            cpp.write_text(FIXTURE, encoding="utf-8")
            compile_fixture(toolchain, cpp, executable, (ROOT / "include", SOURCE))
            ran = subprocess.run([str(executable)], capture_output=True, text=True, timeout=10)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_the_frame_logs_the_ends(self):
        frame = (SOURCE / "live_session_frame.cpp").read_text(encoding="utf-8")
        self.assertIn("ability_end_log::fresh(status, ability_ends_logged_)", frame)


if __name__ == "__main__":
    unittest.main()
