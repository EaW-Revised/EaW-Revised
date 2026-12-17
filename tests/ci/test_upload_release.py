from __future__ import annotations

import contextlib
import io
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/release"))
import upload_release as upload  # noqa: E402

ONE, OTHER = "a" * 40, "b" * 40


def identity(commit: str) -> bytes:
    return f"\x001.2.3+{commit}+gcsync2\x00".encode()


class UploadReleaseTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def release(self, windows: str):
        with zipfile.ZipFile(self.root / "win.zip", "w") as archive:
            archive.writestr("eawr_mods_service.exe", identity(windows))
        (self.root / "update-manifest.json").write_text(f'{{"build_id": "{windows}"}}', encoding="utf-8")
        (self.root / "SHA256SUMS.txt").write_text("sums", encoding="utf-8")
        (self.root / "notes.md").write_text("not an asset", encoding="utf-8")

    def run_main(self, *extra: str, code: int = 0) -> int:
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()), \
                mock.patch.object(upload.subprocess, "run", return_value=mock.Mock(returncode=code)) as run:
            result = upload.main(["v1.2.3", str(self.root), "--repo", "o/r", *extra])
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

    def test_a_manifest_of_another_build_refuses_and_uploads_nothing(self):
        self.release(ONE)
        (self.root / "update-manifest.json").write_text(f'{{"build_id": "{OTHER}"}}', encoding="utf-8")
        self.assertEqual(self.run_main(), 3)
        self.run.assert_not_called()

    def test_dry_run_uploads_nothing(self):
        self.release(ONE)
        self.assertEqual(self.run_main("--dry-run"), 0)
        self.run.assert_not_called()

    def test_a_failed_upload_is_exit_4(self):
        self.release(ONE)
        self.assertEqual(self.run_main(code=1), 4)

    def test_a_missing_gh_is_exit_4(self):
        self.release(ONE)
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()),                 mock.patch.object(upload.subprocess, "run", side_effect=FileNotFoundError("gh")):
            self.assertEqual(upload.main(["v1.2.3", str(self.root), "--repo", "o/r"]), 4)


if __name__ == "__main__":
    unittest.main()
