"""Exercise the AppRun recovery before either native launcher or Godot can start."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


@unittest.skipUnless(os.name == "posix" and shutil.which("flock"), "Linux shell and flock required")
class AppRunRecoveryTest(unittest.TestCase):
    def test_recovery_preserves_play_entry(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            apprun = root / "AppRun"
            shutil.copyfile(ROOT / "tools/release/appimage/AppRun", apprun)
            apprun.chmod(0o755)
            native = root / "eawr"
            native.write_text('#!/bin/sh\nprintf "%s\\n" "$@" > "$ARG_RECORD"\nprintf "%s" "$$" > "$APPIMAGE.confirm-$EAWR_APPIMAGE_HANDOFF"\nsleep 2\n')
            native.chmod(0o755)
            image = root / "EAWR.AppImage"
            image.write_text("new image")
            Path(str(image) + ".previous").write_text("old image")
            Path(str(image) + ".update-pending").write_text(json.dumps(
                {"id": "e" * 32, "owner": 0, "phase": "ready", "sha256": hashlib.sha256(image.read_bytes()).hexdigest()}, indent=2))
            record = root / "args"
            result = subprocess.run([str(apprun), "--play", "--no-dialogs"],
                                    env=dict(os.environ, APPIMAGE=str(image), ARG_RECORD=str(record)),
                                    capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(record.read_text().splitlines(), ["--no-dialogs"])
            self.assertTrue(Path(str(image) + ".update-active").exists())
            self.assertEqual(image.read_text(), "new image")

    def test_missing_previous_bypasses_supervisor(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            apprun = root / "AppRun"
            shutil.copyfile(ROOT / "tools/release/appimage/AppRun", apprun)
            apprun.chmod(0o755)
            native = root / "eawr"
            native.write_text('#!/bin/sh\ntest -z "${EAWR_APPIMAGE_HANDOFF:-}"\n')
            native.chmod(0o755)
            image = root / "EAWR.AppImage"
            image.write_text("current image")
            pending = Path(str(image) + ".update-pending")
            pending.write_text(json.dumps({"id": "f" * 32, "owner": 0, "phase": "ready"}, indent=2))
            result = subprocess.run([str(apprun)], env=dict(os.environ, APPIMAGE=str(image)),
                                    capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(image.read_text(), "current image")
            self.assertTrue(pending.exists())
            self.assertFalse(Path(str(pending) + ".watchdog").exists())

    def test_self_check_passes_but_normal_start_exits(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            apprun = root / "AppRun"
            shutil.copyfile(ROOT / "tools/release/appimage/AppRun", apprun)
            apprun.chmod(0o755)
            native = root / "eawr"
            native.write_text("#!/bin/sh\ncase \"$*\" in *--eawr-self-check*) echo EAWR_SELF_CHECK_OK; exit 0;; esac\nexit 1\n")
            native.chmod(0o755)
            image = root / "EAWR.AppImage"
            image.write_text("new image")
            previous = root / "EAWR.AppImage.previous"
            marker = root / "old-started"
            previous.write_text("#!/bin/sh\nprintf old > \"$1\"\n")
            previous.chmod(0o644)
            env = dict(os.environ, APPIMAGE=str(image))
            check = subprocess.run([str(apprun), "--eawr-self-check"], env=env, capture_output=True, text=True, timeout=10)
            self.assertEqual(check.returncode, 0)
            self.assertIn("EAWR_SELF_CHECK_OK", check.stdout)
            Path(str(image) + ".update-pending").write_text(json.dumps({"id": "a" * 32, "owner": 0, "phase": "ready", "sha256": hashlib.sha256(image.read_bytes()).hexdigest()}, indent=2))
            result = subprocess.run([str(apprun), str(marker)], env=env, capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(marker.read_text(), "old")
            self.assertFalse(previous.exists())
            self.assertTrue(Path(str(image) + ".update-failed").exists())

    def test_interrupted_copy_is_discarded_without_replacing_the_image(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            apprun = root / "AppRun"
            shutil.copyfile(ROOT / "tools/release/appimage/AppRun", apprun)
            apprun.chmod(0o755)
            native = root / "eawr"
            native.write_text("#!/bin/sh\nexit 0\n")
            native.chmod(0o755)
            image = root / "EAWR.AppImage"
            image.write_text("working image")
            previous = root / "EAWR.AppImage.previous"
            previous.write_text("partial copy")
            pending = Path(str(image) + ".update-pending")
            pending.write_text(json.dumps({"id": "b" * 32, "owner": 0, "phase": "preparing"}, indent=2))
            result = subprocess.run([str(apprun)], env=dict(os.environ, APPIMAGE=str(image)),
                                    capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(image.read_text(), "working image")
            self.assertFalse(previous.exists())
            self.assertTrue(Path(str(image) + ".update-failed").exists())

    def test_ready_journal_before_rename_does_not_confirm_the_old_image(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            apprun = root / "AppRun"
            shutil.copyfile(ROOT / "tools/release/appimage/AppRun", apprun)
            apprun.chmod(0o755)
            image = root / "EAWR.AppImage"
            image.write_text("old image")
            previous = root / "EAWR.AppImage.previous"
            marker = root / "old-started"
            previous.write_text("#!/bin/sh\nprintf old > \"$1\"\n")
            previous.chmod(0o644)
            Path(str(image) + ".update-pending").write_text(json.dumps(
                {"id": "c" * 32, "owner": 0, "phase": "ready", "sha256": "0" * 64}, indent=2))
            result = subprocess.run([str(apprun), str(marker)], env=dict(os.environ, APPIMAGE=str(image)),
                                    capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(marker.read_text(), "old")
            self.assertFalse(Path(str(image) + ".update-active").exists())

    def test_loop_guard_is_consumed_before_native_start(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            apprun = root / "AppRun"
            shutil.copyfile(ROOT / "tools/release/appimage/AppRun", apprun)
            apprun.chmod(0o755)
            native = root / "eawr"
            native.write_text("#!/bin/sh\ntest -z \"${EAWR_RECOVERY_ONCE:-}\"\n")
            native.chmod(0o755)
            image = root / "EAWR.AppImage"
            image.write_text("old image")
            Path(str(image) + ".previous").write_text("recovery copy")
            Path(str(image) + ".update-pending").write_text(json.dumps(
                {"id": "d" * 32, "owner": 0, "phase": "ready"}, indent=2))
            result = subprocess.run([str(apprun)],
                                    env=dict(os.environ, APPIMAGE=str(image), EAWR_RECOVERY_ONCE="1"),
                                    capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertTrue(Path(str(image) + ".previous").exists())


if __name__ == "__main__":
    unittest.main()
