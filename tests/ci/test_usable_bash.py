"""usable_bash(): never the WSL launcher stub on Windows, Git's bash first, shutil.which on Linux."""
import os
import pathlib
import re
import sys
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "common"))
import usable_bash as ub  # noqa: E402


class UsableBashTests(unittest.TestCase):
    def test_stub_paths_are_recognised(self):
        with mock.patch.dict(os.environ, {"SystemRoot": "C:/Windows"}):
            self.assertTrue(ub.is_wsl_stub("C:/Windows/System32/bash.exe"))
            self.assertTrue(ub.is_wsl_stub(r"C:\WINDOWS\system32\bash.exe"))
            self.assertTrue(ub.is_wsl_stub("C:/Users/<user>/AppData/Local/Microsoft/WindowsApps/bash.exe"))
            self.assertFalse(ub.is_wsl_stub("C:/Program Files/Git/bin/bash.exe"))

    def test_posix_uses_which(self):
        with mock.patch.object(ub.os, "name", "posix"), mock.patch.object(ub.shutil, "which", return_value="/bin/bash"):
            self.assertEqual(ub.usable_bash(), "/bin/bash")

    def test_windows_never_returns_stub_from_path(self):
        with mock.patch.object(ub.os, "name", "nt"), mock.patch.object(ub, "_git_roots", return_value=[]), \
                mock.patch.dict(os.environ, {"SystemRoot": "C:/Windows"}), \
                mock.patch.object(ub.shutil, "which", return_value=r"C:\WINDOWS\system32\bash.exe"):
            self.assertIsNone(ub.usable_bash())

    def test_windows_prefers_git_bash(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp) / "Git"
            (root / "bin").mkdir(parents=True)
            (root / "bin" / "bash.exe").write_bytes(b"")
            with mock.patch.object(ub.os, "name", "nt"), mock.patch.object(ub, "_git_roots", return_value=[root]), \
                    mock.patch.object(ub.shutil, "which", return_value="C:/Windows/System32/bash.exe"):
                self.assertEqual(ub.usable_bash(), str(root / "bin" / "bash.exe"))

    def test_no_other_file_looks_for_bash_itself(self):
        # #8707: on a Windows host without a WSL distribution the bash on PATH is a launcher that only fails.
        allowed = {"tools/common/usable_bash.py",
                   "tests/ci/build_queue_recovery_cases.py", "tests/ci/test_build_lock.py", "tests/ci/test_linux_build.py",  # POSIX only
                   "tests/ci/kit_host_package_cases.py", "tests/ci/test_provision_linux_runner.py"}  # run each candidate first
        lookup = re.compile(r"""which\(\s*["']bash(?:\.exe)?["']""")
        found = {path.relative_to(ROOT).as_posix() for folder in ("tests", "tools") for path in (ROOT / folder).rglob("*.py")
                 if lookup.search(path.read_text(encoding="utf-8", errors="replace"))}
        self.assertEqual(found, allowed, "use tools/common/usable_bash.py, or list a file with its reason")


if __name__ == "__main__":
    unittest.main()
