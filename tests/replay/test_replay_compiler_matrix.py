#!/usr/bin/env python3
"""The compiler matrix compares every replay of every build and accepts no missing evidence (#1985)."""
import contextlib
import importlib.util
import io
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("replay_compiler_matrix", ROOT / "tools/replay_compiler_matrix.py")
matrix = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(matrix)


def digest(text):
    return matrix.hashlib.sha256(text.encode()).hexdigest()


class CompilerMatrixTests(unittest.TestCase):
    """The builds are files whose names a stand-in for subprocess.run looks up in `self.faults`."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.tests = self.root / "tests"
        self.add("replay/v1.eawr-replay", 1)
        self.add("replay/battle.eawr-replay", 2)
        self.add("replay/mutated-v1.eawr-replay", 1)
        self.add("galactic/space.eawr-gcreplay", 9)
        for name in ("gcc", "clang"):
            (self.root / name).write_text(name, encoding="utf-8")
        self.faults = {}
        self.calls = []

    def add(self, name, version, ticks=5):
        path = self.tests / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(b"EAWRPLY\0" + struct.pack("<HH", version, 96) + bytes(84))
        offset = 88 if name.endswith(".eawr-gcreplay") else 42 if version >= 6 else 40
        data = bytearray(path.read_bytes())
        struct.pack_into("<Q", data, offset, ticks)
        path.write_bytes(data)

    def program(self, command, **_):
        options = dict(zip(command[1::2], command[2::2]))
        build, workers = Path(command[0]).name, int(options["--workers"])
        replay = Path(options.get("--replay") or options["--galactic-replay"]).name
        self.calls.append((build, workers, replay))
        fault = self.faults.get((build, workers, replay)) or self.faults.get((build, replay)) or {}
        if fault.get("needs_game") and "--game-root" not in options:
            return subprocess.CompletedProcess(command, 3, "", "--game-root is required for this replay")
        if "exit" in fault:
            return subprocess.CompletedProcess(command, fault["exit"], "", fault.get("text", ""))
        ticks = fault.get("ticks", 5)
        for option, kind in (("--hash-out", "hashes"), ("--snapshot-out", "snapshots"), ("--events-out", "events")):
            if option not in options or kind == fault.get("missing"):
                continue
            rows = ["tick,sha256"] + [
                f"{tick},{digest(f'{replay} {kind} {tick} ' + str(tick >= fault.get(kind, 99)))}"
                for tick in range(1, ticks + 1)]
            Path(options[option]).write_bytes(("\n".join(rows) + "\n").encode())
        return subprocess.CompletedProcess(command, 0, "", "")

    def run_matrix(self, *extra):
        output = io.StringIO()
        with mock.patch.object(matrix.subprocess, "run", side_effect=self.program), \
                contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
            code = matrix.main(["--build", f"gcc={self.root / 'gcc'}", "--build", f"clang={self.root / 'clang'}",
                                "--tests", str(self.tests), "--out", str(self.root / "out"), *extra])
        path = self.root / "out/matrix.json"
        return code, output.getvalue(), json.loads(path.read_text(encoding="utf-8")) if path.exists() else None

    def test_equal_builds_agree_and_every_combination_ran(self):
        code, _, result = self.run_matrix()
        self.assertEqual(code, 0)
        self.assertEqual(result["summary"], {"agree": 3})
        self.assertEqual(sorted(self.calls), sorted(
            (build, workers, replay) for build in ("gcc", "clang") for workers in (1, 8)
            for replay in ("v1.eawr-replay", "battle.eawr-replay", "space.eawr-gcreplay")))

    def test_a_divergent_build_names_its_first_tick(self):
        self.faults[("clang", "battle.eawr-replay")] = {"hashes": 4, "snapshots": 3}
        code, output, result = self.run_matrix()
        self.assertEqual(code, 1)
        self.assertIn("replay/battle.eawr-replay: clang, 8 workers: first divergent tick 3 (hashes, snapshots)", output)
        rows = result["fixtures"]["replay/battle.eawr-replay"]["divergences"]
        self.assertEqual([(row["build"], row["workers"], row["first_divergent_tick"]) for row in rows],
                         [("clang", 1, 3), ("clang", 8, 3)])
        self.assertEqual(result["summary"], {"agree": 2, "diverged": 1})

    def test_a_worker_count_of_the_reference_build_can_diverge(self):
        self.faults[("gcc", 8, "space.eawr-gcreplay")] = {"hashes": 2}
        code, output, _ = self.run_matrix()
        self.assertEqual(code, 1)
        self.assertIn("galactic/space.eawr-gcreplay: gcc, 8 workers: first divergent tick 2", output)

    def test_too_few_ticks_fail_even_when_every_build_agrees(self):
        self.add("replay/wide.eawr-replay", 6)
        for name in ("v1.eawr-replay", "wide.eawr-replay", "space.eawr-gcreplay"):
            with self.subTest(name=name):
                self.faults = {(build, name): {"ticks": 3} for build in ("gcc", "clang")}
                code, output, result = self.run_matrix()
                self.assertEqual(code, 1)
                self.assertIn(f"{name}: clang, 8 workers: 3 hash rows for a replay of 5 ticks", output)
                self.assertEqual(result["summary"], {"agree": 3, "failed": 1})

    def test_the_same_program_twice_is_refused_and_an_old_report_is_removed(self):
        self.assertEqual(self.run_matrix()[0], 0)
        (self.root / "clang").write_text("gcc", encoding="utf-8")
        with self.assertRaises(SystemExit) as caught:
            self.run_matrix()
        self.assertEqual(caught.exception.code, 2)
        self.assertFalse((self.root / "out/matrix.json").exists())
        (self.root / "clang").write_text("other", encoding="utf-8")
        self.assertEqual(self.run_matrix()[0], 0)
        (self.root / "clang").write_text("clang", encoding="utf-8")
        for path in self.tests.rglob("*replay"):
            if path.is_file():
                path.unlink()
        code, _, result = self.run_matrix()
        self.assertEqual((code, result), (1, None))

    def test_missing_traces_and_failed_runs_fail_even_after_a_good_run(self):
        self.assertEqual(self.run_matrix()[0], 0)
        for fault, text in (({"missing": "snapshots"}, "missing required result"), ({"exit": 3, "text": "boom"}, "boom")):
            with self.subTest(fault=fault):
                self.faults = {("clang", 8, "battle.eawr-replay"): fault}
                code, output, result = self.run_matrix()
                self.assertEqual(code, 1)
                self.assertIn(text, output)
                self.assertEqual(result["fixtures"]["replay/battle.eawr-replay"]["status"], "failed")

    def test_game_data_replays_are_named_and_not_counted(self):
        self.faults = {(build, "battle.eawr-replay"): {"needs_game": True} for build in ("gcc", "clang")}
        code, output, result = self.run_matrix()
        self.assertEqual(code, 0)
        self.assertIn("not compared, needs game data: replay/battle.eawr-replay", output)
        self.assertEqual(result["summary"], {"agree": 2, "needs game data": 1})
        # One build asking for data that the other does not need is a difference between the builds.
        del self.faults[("gcc", "battle.eawr-replay")]
        self.assertEqual(self.run_matrix()[0], 1)
        # With a game root it is compared like the others.
        self.faults = {("gcc", "battle.eawr-replay"): {"needs_game": True},
                       ("clang", "battle.eawr-replay"): {"needs_game": True, "hashes": 5}}
        code, output, _ = self.run_matrix("--game-root", str(self.root))
        self.assertEqual(code, 1)
        self.assertIn("battle.eawr-replay: clang, 1 workers: first divergent tick 5", output)

    def test_replays_without_ticks_are_no_evidence(self):
        for name, version in (("replay/v1.eawr-replay", 1), ("replay/battle.eawr-replay", 2),
                              ("galactic/space.eawr-gcreplay", 9)):
            self.add(name, version, 0)
            self.faults |= {(build, Path(name).name): {"ticks": 0} for build in ("gcc", "clang")}
        code, output, result = self.run_matrix()
        self.assertEqual(code, 1)
        self.assertEqual(result["summary"], {"no ticks": 3})
        self.assertIn("no replay was compared", output)

    def test_a_run_that_differs_from_the_committed_hashes_fails(self):
        pins = self.tests / "replay/v1.hashes.csv"
        self.run_matrix()
        good = (self.root / "out/gcc/replay/v1.eawr-replay.workers-1.hashes.csv").read_text(encoding="utf-8")
        pins.write_text(good, encoding="utf-8", newline="\n")
        code, output, result = self.run_matrix()
        self.assertEqual(code, 0)
        self.assertEqual([result["fixtures"][name]["pins"] for name in
                          ("replay/v1.eawr-replay", "replay/battle.eawr-replay")], ["match", "none"])
        self.assertIn("only compared with each other: galactic/space.eawr-gcreplay, replay/battle.eawr-replay", output)
        lines = good.splitlines(keepends=True)
        for text, tick in (("".join(lines[:3]) + f"3,{digest('other')}\n" + "".join(lines[4:]), 3),
                           ("".join(lines[:5]), 5)):
            with self.subTest(tick=tick):
                pins.write_text(text, encoding="utf-8", newline="\n")
                code, output, result = self.run_matrix()
                self.assertEqual((code, result["fixtures"]["replay/v1.eawr-replay"]["pins"]), (1, "differ"))
                self.assertIn(f"differs from the committed hashes v1.hashes.csv, first at tick {tick}", output)
                self.assertNotIn("without the tables", output)
                self.assertEqual(result["summary"], {"agree": 2, "failed": 1})

    def test_only_the_named_replays_without_tables_may_differ_from_their_hashes(self):
        self.add("replay/fixtures/tactical-motion.eawr-replay", 2)
        (self.tests / "replay/fixtures/tactical-motion.hashes.csv").write_text(
            f"tick,sha256\n1,{digest('other')}\n", encoding="utf-8", newline="\n")
        code, output, result = self.run_matrix()
        self.assertEqual((code, result["fixtures"]["replay/fixtures/tactical-motion.eawr-replay"]["pins"]), (0, "differ"))
        self.assertIn("compared without the tables of its committed hashes: replay/fixtures/tactical-motion", output)
        for name in matrix.WITHOUT_TABLES:
            self.assertTrue((ROOT / "tests" / name).is_file(), name)

    def test_wrong_command_lines_are_refused(self):
        for arguments in (["--build", f"a={self.root / 'gcc'}"],
                          ["--build", f"a={self.root / 'gcc'}", "--build", f"a={self.root / 'clang'}"],
                          ["--build", f"a={self.root / 'gcc'}", "--build", f"b={self.root / 'none'}"],
                          ["--build", f"a={self.root / 'gcc'}", "--build", f"b={self.root / 'clang'}", "--workers", "1,1"]):
            with self.subTest(arguments=arguments), self.assertRaises(SystemExit) as caught, \
                    contextlib.redirect_stderr(io.StringIO()):
                matrix.main([*arguments, "--out", str(self.root / "out")])
            self.assertEqual(caught.exception.code, 2)

    def test_the_committed_replays_are_all_found(self):
        found = matrix.discover(ROOT / "tests")
        for name in ("replay/fixtures/original-v1.eawr-replay", "replay/fixtures/tactical-v2.eawr-replay",
                     "skirmish/fixtures/m2-start.eawr-replay", "galactic/fixtures/corpus/coop-orders.eawr-gcreplay",
                     "galactic/fixtures/outcome-corpus/space-loss.eawr-gcreplay"):
            self.assertIn(name, found)
        self.assertFalse([name for name in found if "mutated" in name])
        self.assertEqual(matrix.trace_kinds(found["replay/fixtures/original-v1.eawr-replay"]), ("hashes",))
        self.assertEqual(matrix.trace_kinds(found["replay/fixtures/tactical-v2.eawr-replay"]),
                         ("hashes", "events", "snapshots"))


if __name__ == "__main__":
    unittest.main()
