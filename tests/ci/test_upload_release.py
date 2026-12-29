from __future__ import annotations

import contextlib
import hashlib
import io
import shutil
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/release"))
sys.path.insert(0, str(ROOT / "tests/ci"))
import upload_release as upload  # noqa: E402
from signed_pe_test_support import fake_sign, make_pe  # noqa: E402

ONE, OTHER = "a" * 40, "b" * 40


def identity(commit: str) -> bytes:
    return f"\x001.2.3+{commit}+gcsync2\x00".encode()


def manifest(commit: str) -> str:
    return f'{{"tag": "v1.2.3", "version": "1.2.3", "build_id": "{commit}"}}'


class UploadReleaseTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def release(self, windows: str):
        with zipfile.ZipFile(self.root / "win.zip", "w") as archive:
            archive.writestr("eawr_mods_service.exe", identity(windows))
        (self.root / "update-manifest.json").write_text(manifest(windows), encoding="utf-8")
        (self.root / "SHA256SUMS.txt").write_text("sums", encoding="utf-8")
        (self.root / "notes.md").write_text("not an asset", encoding="utf-8")

    mac = False  # True: the folder must hold the Mac app, as in a real upload

    def run_main(self, *extra: str, code: int = 0) -> int:
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()), \
                mock.patch.object(upload.subprocess, "run", return_value=mock.Mock(returncode=code)) as run:
            result = upload.main(["v1.2.3", str(self.root), "--repo", "o/r", *(() if self.mac else ("--without-mac",)), *extra])
        self.run = run
        return result

    def test_one_build_uploads_the_assets_without_clobber(self):
        self.release(ONE)
        self.assertEqual(self.run_main(), 0)
        command = self.run.call_args.args[0]
        self.assertEqual(command[:4], ["gh", "release", "upload", "v1.2.3"])
        self.assertEqual(sorted(Path(item).name for item in command[4:-2]),
                         ["SHA256SUMS.txt", "update-manifest.json", "win.zip"])
        self.assertNotIn("--clobber", command)

    def setup_file(self, name: str = "eaw-revised-v1.2.3-windows-x64-setup.exe", signed: bool = True, listed: bool = True,
                   sums_for: bytes | None = None) -> Path:
        path = self.root / name
        data = make_pe(b"setup", overlay=b"installer")
        path.write_bytes(fake_sign(data) if signed else data)
        if listed:
            with (self.root / "SHA256SUMS.txt").open("a", encoding="utf-8", newline="\n") as sums:
                sums.write(f"{hashlib.sha256(sums_for or path.read_bytes()).hexdigest()}  {name}\n")
        return path

    def uploaded(self) -> list[str]:
        return sorted(Path(item).name for item in self.run.call_args.args[0][4:-2])

    def test_a_signed_listed_installer_of_this_tag_is_uploaded(self):
        self.release(ONE)
        (self.root / "SHA256SUMS.txt").write_text("", encoding="utf-8")
        self.setup_file()
        self.assertEqual(self.run_main(), 0)
        self.assertIn("eaw-revised-v1.2.3-windows-x64-setup.exe", self.uploaded())
        (self.root / "other.exe").write_bytes(b"MZ")
        self.assertEqual(self.run_main(), 0)
        self.assertNotIn("other.exe", self.uploaded())

    def test_a_stray_installer_refuses_the_upload(self):
        """The reviewer's repro (#10869): an unsigned installer of another tag, unlisted, beside a good release."""
        for case, kwargs in (("unsigned, unlisted, another tag", dict(name="eaw-revised-v0.0.1-windows-x64-setup.exe", signed=False, listed=False)),
                             ("another tag, signed and listed", dict(name="eaw-revised-v0.0.1-windows-x64-setup.exe")),
                             ("unsigned", dict(signed=False)),
                             ("not listed", dict(listed=False)),
                             ("listed with another hash", dict(sums_for=b"not the file"))):
            with self.subTest(case):
                shutil.rmtree(self.root)
                self.root.mkdir()
                self.release(ONE)
                (self.root / "SHA256SUMS.txt").write_text("", encoding="utf-8")
                self.setup_file(**kwargs)
                self.assertEqual(self.run_main(), 3)
                self.run.assert_not_called()

    def test_a_manifest_of_another_build_refuses_and_uploads_nothing(self):
        self.release(ONE)
        (self.root / "update-manifest.json").write_text(manifest(OTHER), encoding="utf-8")
        self.assertEqual(self.run_main(), 3)
        self.run.assert_not_called()

    def test_plain_programs_under_a_preview_tag_are_not_uploaded(self):
        self.release(ONE)
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as err, \
                mock.patch.object(upload.subprocess, "run") as run:
            self.assertEqual(upload.main(["v1.2.3-preview.1", str(self.root), "--repo", "o/r", "--without-mac"]), 3)
        run.assert_not_called()
        self.assertIn("calls itself 1.2.3, not 1.2.3-preview.1", err.getvalue())

    def test_dry_run_uploads_nothing(self):
        self.release(ONE)
        self.assertEqual(self.run_main("--dry-run"), 0)
        self.run.assert_not_called()

    def test_a_release_without_the_mac_app_is_refused(self):
        self.release(ONE)
        self.assertEqual(self.run_main(), 0)  # --without-mac
        self.mac = True
        for extra in ((), ("--dry-run",)):
            with self.subTest(extra):
                self.assertEqual(self.run_main(*extra), 3)
                self.run.assert_not_called()

    def test_a_mac_app_of_another_tag_is_refused(self):
        self.mac = True
        self.release(ONE)
        app = self.root / "eaw-revised-v1.2.3-macos-arm64.zip"
        with zipfile.ZipFile(app, "w") as archive:
            archive.writestr("top/eawr_mods_service", identity(OTHER))
        self.assertEqual(self.run_main(), 3)  # without its update manifest no Mac launcher would find it
        self.run.assert_not_called()
        upload.check_release_builds.update_manifest.write_macos(app, self.root, "v1.2.3", OTHER)
        self.assertEqual(self.run_main(), 0)
        self.assertLessEqual({app.name, "update-manifest-macos.json"}, set(self.uploaded()))
        app.rename(self.root / "eaw-revised-v0.0.1-macos-arm64.zip")
        self.assertEqual(self.run_main(), 3)
        self.run.assert_not_called()

    def test_a_failed_upload_is_exit_4(self):
        self.release(ONE)
        self.assertEqual(self.run_main(code=1), 4)

    def test_a_missing_gh_is_exit_4(self):
        self.release(ONE)
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()),                 mock.patch.object(upload.subprocess, "run", side_effect=FileNotFoundError("gh")):
            self.assertEqual(upload.main(["v1.2.3", str(self.root), "--repo", "o/r", "--without-mac"]), 4)


if __name__ == "__main__":
    unittest.main()
