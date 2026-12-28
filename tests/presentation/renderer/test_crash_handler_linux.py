"""Real Linux crashes: the signal, the module+offset frames, the log tail, privacy and the way the process ends (#1843)."""
import os
from pathlib import Path
import re
import resource
import signal
import subprocess
import sys
import tempfile
import unittest

PROBE = Path(sys.argv.pop(1)).resolve()


class LinuxCrashReportTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.log = self.root / "godot.log"
        self.log.write_text("EAWR front end\n", encoding="utf-8")
        self.report = self.root / "crash-report.txt"

    def probe(self, mode, log=None, **options):
        environment = dict(os.environ, HOME="/home/private-player")
        environment.update(options.pop("env", {}))
        return subprocess.run([str(PROBE), str(log or self.log), mode], env=environment, capture_output=True, text=True,
                              timeout=30, preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_CORE, (0, 0)), **options)

    def crash(self, mode, ending, **options):
        done = self.probe(mode, **options)
        self.assertEqual(done.returncode, -ending, (done.returncode, done.stderr))
        return self.report.read_text(encoding="utf-8")

    def frames(self, report):
        return re.findall(r"^0x[0-9a-f]+ (\S+)\+(0x[0-9a-f]+)$", report, re.M)

    def assert_functions(self, frames, functions):
        """The offsets are the ones the symbol tools take for a PIE program."""
        symbols = subprocess.run(["nm", "-C", "--defined-only", "-n", str(PROBE)], capture_output=True, text=True)
        table = [(int(row.split()[0], 16), row.split(" ", 2)[2]) for row in symbols.stdout.splitlines()]
        for (_, offset), function in zip(frames, functions):
            if table:
                self.assertIn(function, [name for start, name in table if start <= int(offset, 16)][-1], frames)

    def test_a_fault_names_the_signal_and_the_calling_functions(self):
        report = self.crash("fault", signal.SIGSEGV)
        self.assertIn("Build: 0.1.0+crash_probe\n", report)
        self.assertIn("Signal: 0xb SIGSEGV", report)
        self.assertIn("\nFault address: 0x0\n", report)
        self.assertIn("EAWR front end", report)
        self.assertIn("EAWR crash files (local only): ", self.log.read_text(encoding="utf-8"))
        frames = self.frames(report)
        self.assertGreaterEqual(len(frames), 4, report)
        self.assertEqual([name for name, _ in frames[:4]], [PROBE.name] * 4, report)
        self.assert_functions(frames, ("fault_inner", "fault_middle", "fault_outer"))

    def test_a_call_through_a_null_pointer_names_the_caller(self):
        report = self.crash("null-call", signal.SIGSEGV)
        self.assertIn("\nAddress: 0x0\n", report)
        self.assertIn("\n0x0 <unknown module>\n", report)
        frames = self.frames(report)
        self.assertEqual([name for name, _ in frames[:1]], [PROBE.name], report)
        self.assert_functions(frames, ("calls_null",))

    def test_other_endings_keep_their_signal(self):
        self.assertIn("SIGSEGV", self.crash("test-crash", signal.SIGSEGV))
        self.assertIn("SIGABRT (failed check or uncaught exception)", self.crash("exception", signal.SIGABRT))

    def test_a_stack_overflow_still_writes_a_report(self):
        self.assertGreater(len(self.frames(self.crash("overflow", signal.SIGSEGV))), 5)

    def test_worker_threads_write_one_whole_report(self):
        for mode in ("thread", "many"):
            with self.subTest(mode=mode):
                report = self.crash(mode, signal.SIGSEGV)
                self.assertEqual(report.count("EAWR crash report"), 1)
                self.assertIn("Last log bytes", report)
                self.assertEqual(self.log.read_text(encoding="utf-8").count("EAWR crash files"), 1)
                self.log.write_text("", encoding="utf-8")

    def test_the_engine_handler_still_runs_afterwards(self):
        done = self.probe("engine")
        self.assertEqual((done.returncode, done.stdout), (77, "engine handler ran\n"))
        self.assertIn("SIGSEGV", self.report.read_text(encoding="utf-8"))

    def test_the_log_tail_is_bounded_and_hides_the_home_folder(self):
        home = str(self.root)
        self.log.write_text("discarded\n" * 1700 + "x" * 20000 + f"\nlast marker\n{home}/save\npartial {home[:-3]}",
                            encoding="utf-8")
        report = self.crash("fault", signal.SIGSEGV, env={"HOME": home + "/"})
        self.assertIn("last marker\n<home>/save\npartial <home>", report)
        self.assertNotIn("xxx", report)
        self.assertNotIn(home[:-3], report)
        self.assertIn("(local only): <home>/crash-report.txt", self.log.read_text(encoding="utf-8"))

    def test_without_a_home_folder_the_log_stays_out(self):
        report = self.crash("fault", signal.SIGSEGV, env={"HOME": ""})
        self.assertNotIn("EAWR front end", report)
        self.assertIn("beside the active Godot log", self.log.read_text(encoding="utf-8"))

    def test_a_relative_path_and_a_missing_folder(self):
        done = self.probe("fault", log="new/godot.log", cwd=self.root)
        self.assertEqual(done.returncode, -signal.SIGSEGV)
        self.assertTrue((self.root / "new/crash-report.txt").is_file())

    def test_no_crash_leaves_no_file(self):
        for mode in ("healthy", "long-path"):
            self.assertEqual(self.probe(mode).returncode, 0)
        self.assertEqual(self.probe("uninstalled").returncode, -signal.SIGSEGV)
        self.assertFalse(self.report.exists())


if __name__ == "__main__":
    unittest.main()
