"""PF #8580: where the heap compaction and the census marks sit in the battle return path (source contracts).

The viewer cannot run without a GPU, so the order is checked in the source: the "returned" census mark is taken at the
return itself (the 8578 run lost it because it was a delayed thread that the run outlived), the settled mark and the
one compaction come at the settle point, the compaction mark comes after the worker ended, and nothing of the
simulation, the network or the replay is reachable from the compaction code.
"""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HANDOFF = (ROOT / "apps/viewer/src/galactic/galactic_handoff.cpp").read_text(encoding="utf-8")
INTERNAL = (ROOT / "apps/viewer/src/galactic/galactic_mode_internal.hpp").read_text(encoding="utf-8")
HEADER = (ROOT / "include/eawr/diagnostics/heap_compaction.hpp").read_text(encoding="utf-8")
SOURCE = (ROOT / "src/core/heap_compaction.cpp").read_text(encoding="utf-8")


def function_body(text: str, signature: str) -> str:
    start = text.index(signature)
    brace = text.index("{", start)
    depth = 0
    for index in range(brace, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[brace:index + 1]
    raise AssertionError("unbalanced body: " + signature)


class ReturnPathOrder(unittest.TestCase):
    def setUp(self):
        self.transition = function_body(HANDOFF, "bool GalacticMode::State::process_battle_transition")

    def test_returned_mark_is_taken_at_the_return(self):
        ret = self.transition.index('"EAWR campaign battle: returned conflict="')
        mark = self.transition.index('MemoryAttribution::load_mark("campaign.returned")')
        settle = self.transition.index("cycles.push_back")
        self.assertLess(ret, mark)
        self.assertLess(mark, settle)

    def test_no_delayed_event_hook(self):
        # The 8578 run named the mark with a 30 s delay and ended 16 s after the return: no file.
        self.assertNotIn("HeapCensus::event", HANDOFF)
        self.assertNotIn("sleep_for", HANDOFF)

    def test_one_compaction_at_the_return_transition_not_in_a_later_frame(self):
        ret = self.transition.index("returned = true")
        mark = self.transition.index('MemoryAttribution::load_mark("campaign.returned")')
        start = self.transition.index("start_heap_compaction()")
        push = self.transition.index("cycles.push_back")
        settled = self.transition.index('MemoryAttribution::load_mark("campaign.returned.settled")')
        self.assertLess(ret, mark)
        self.assertLess(mark, start)       # the state before the compaction is marked first
        self.assertLess(start, push)       # and it starts in the return branch, not at the settle point
        self.assertLess(push, settled)
        self.assertEqual(self.transition.count("start_heap_compaction()"), 1)
        settle_branch = self.transition[push:]
        self.assertNotIn("start_heap_compaction", settle_branch)

    def test_compacted_mark_waits_for_the_worker(self):
        guard = self.transition.index("heap_compaction_mark_due && heap_compaction && !heap_compaction->running()")
        mark = self.transition.index('load_mark("campaign.returned.compacted")')
        self.assertLess(guard, mark)
        self.assertLess(mark, self.transition.index("sync_battle_viewport()"))

    def test_bytes_and_probe_only_with_memory_attribution(self):
        body = function_body(HANDOFF, "void GalacticMode::State::start_heap_compaction")
        self.assertIn("config.measure = MemoryAttribution::enabled();", body)
        self.assertIn("bool measure{false};", HEADER)

    def test_compaction_starts_only_at_the_settle_point(self):
        for path in (ROOT / "apps/viewer/src").rglob("*.[ch]pp"):
            text = path.read_text(encoding="utf-8", errors="ignore")
            if path.name in ("galactic_handoff.cpp", "galactic_mode_internal.hpp"):
                continue
            self.assertNotIn("HeapCompactionRunner", text, str(path))
            self.assertNotIn("compact_if_slack", text, str(path))
        for path in (ROOT / "src").rglob("*.[ch]pp"):
            if path.name == "heap_compaction.cpp":
                continue
            self.assertNotIn("compact_if_slack", path.read_text(encoding="utf-8", errors="ignore"), str(path))


class NoSimulationReach(unittest.TestCase):
    def test_start_function_touches_no_game_state(self):
        body = function_body(HANDOFF, "void GalacticMode::State::start_heap_compaction")
        for forbidden in ("game->", "galaxy->", "sim::", "session", "advance_to", "replay", "net::"):
            self.assertNotIn(forbidden, body, forbidden)
        # The line is written with plain stdio on the worker, never through a Godot object.
        self.assertIn("std::fprintf(stdout", body)
        self.assertNotIn("UtilityFunctions", body)

    def test_the_compaction_covers_both_heaps(self):
        # With mimalloc our C++ memory is outside the process heap: compacting only that heap would leave it.
        self.assertIn("HeapCompactionRunner>(battle_return_heap())", HANDOFF)
        body = function_body(HANDOFF, "class BattleReturnHeap final")
        compact = body[body.index("bool compact()"):]
        self.assertIn("platform::game_heap::give_back_free_memory();", compact)
        self.assertIn("return process_.compact();", compact)

    def test_component_includes_nothing_of_the_simulation(self):
        for text in (HEADER, SOURCE):
            for include in re.findall(r'#include\s+[<"]([^>"]+)[>"]', text):
                self.assertFalse(include.startswith(("eawr/sim", "eawr/net", "eawr/platform", "eawr/replay", "eawr/campaign")), include)

    def test_state_members_are_presentation_only(self):
        self.assertIn("std::unique_ptr<diagnostics::HeapCompactionRunner> heap_compaction;", INTERNAL)
        self.assertIn("heap_compaction_mark_due", INTERNAL)


class LogLineRegistration(unittest.TestCase):
    def test_one_code_defined_once(self):
        self.assertEqual(len(re.findall(r'"EAWR-MEM-0001"', HEADER)), 1)
        self.assertNotIn("EAWR-MEM-0001", HANDOFF + SOURCE)
        self.assertNotIn("EAWR-MEM-0001", INTERNAL)


if __name__ == "__main__":
    unittest.main()
