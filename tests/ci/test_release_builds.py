"""One build identity in every file of a release (tools/release/check_release_builds.py)."""
from __future__ import annotations

import contextlib
import io
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/release"))
import check_release_builds as builds  # noqa: E402
import launcher_artifact  # noqa: E402

ONE, OTHER = "a" * 40, "b" * 40
STAND_IN = b"MZ stand-in EAWR-STEAM-STANDIN-1"


def binary(commit: str, label: str = "1.2.3", extra: str = "") -> bytes:
    return b"\x00text\x00" + f"{label}+{commit}{extra}+gcsync2".encode() + b"\x00more\x00"


def elf_image(squashfs: bytes) -> bytes:
    """A 64-bit ELF header whose empty section table ends where the squashfs image starts."""
    head = bytearray(64)
    head[:6] = b"\x7fELF\x02\x01"
    head[40:48] = (64).to_bytes(8, "little")
    return bytes(head) + squashfs


class ReleaseBuildsTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def release(self, windows: bytes, linux: bytes, build_id: str = ONE, stand_in: bytes | None = STAND_IN) -> Path:
        with zipfile.ZipFile(self.root / "game-windows-x64-player.zip", "w") as archive:
            archive.writestr("game/project/bin/libeawr_viewer.windows.template_release.x86_64.dll", windows)
            archive.writestr("game/eawr_mods_service.exe", windows)
            archive.writestr("game/README.txt", "no identity here")
            if stand_in is not None:
                archive.writestr("game/eawr_steam_start.exe", stand_in)
        with zipfile.ZipFile(self.root / "game-linux-x64-developer.zip", "w") as archive:
            archive.writestr("game/bin/sim_headless", linux)
        self.manifest(builds.MANIFESTS[0], build_id)
        return self.root

    def manifest(self, name: str, build_id: str, version: str = "1.2.3") -> None:
        (self.root / name).write_text(json.dumps({"tag": "v" + version, "version": version, "build_id": build_id}), encoding="utf-8")

    def run_main(self) -> int:
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            return builds.main([str(self.root)])

    def test_one_build_passes(self):
        lines, problems = builds.check(self.release(binary(ONE), binary(ONE)))
        self.assertEqual(problems, [])
        self.assertEqual(len(lines), 2)
        self.assertEqual(self.run_main(), 0)

    def test_a_windows_player_without_the_steam_stand_in_fails(self):
        _, problems = builds.check(self.release(binary(ONE), binary(ONE), stand_in=None))
        self.assertEqual(problems, ["game-windows-x64-player.zip: the Steam stand-in eawr_steam_start.exe is missing from the player kit"])
        self.assertEqual(self.run_main(), 1)

    def test_a_stand_in_without_its_mark_or_not_at_the_kit_root_fails(self):
        _, problems = builds.check(self.release(binary(ONE), binary(ONE), stand_in=b"MZ some other program"))
        self.assertEqual(len(problems), 1)
        self.assertIn("does not carry the stand-in mark", problems[0])
        self.release(binary(ONE), binary(ONE), stand_in=None)
        with zipfile.ZipFile(self.root / "game-windows-x64-player.zip", "a") as archive:
            archive.writestr("game/project/eawr_steam_start.exe", STAND_IN)
        self.assertIn("is missing from the player kit", builds.check(self.root)[1][0])

    def test_only_the_windows_player_needs_the_stand_in(self):
        # The developer zip and the Linux archives carry none; the stand-in names stay in step with the packager.
        self.assertEqual((builds.STAND_IN, builds.STAND_IN_MARK), (launcher_artifact.STEAM_STAND_IN, launcher_artifact.STEAM_STAND_IN_MARK))
        self.release(binary(ONE), binary(ONE))
        with zipfile.ZipFile(self.root / "game-windows-x64-developer.zip", "w") as archive:
            archive.writestr("game/bin/sim_headless.exe", binary(ONE))
        self.assertEqual(builds.check(self.root)[1], [])

    def test_two_commits_of_one_version_fail(self):
        _, problems = builds.check(self.release(binary(ONE), binary(OTHER)))
        self.assertTrue(any("cannot join each other" in problem for problem in problems))
        self.assertEqual(self.run_main(), 1)

    def test_two_labels_of_one_commit_fail(self):
        _, problems = builds.check(self.release(binary(ONE, "1.2.3-preview.2"), binary(ONE, "1.2.3")))
        self.assertTrue(any("cannot join each other" in problem for problem in problems))

    def test_a_preview_whose_programs_report_the_plain_version_fails(self):
        preview = "1.2.3-preview.2"
        self.release(binary(ONE, preview), binary(ONE, preview))
        self.manifest(builds.MANIFESTS[0], ONE, preview)
        self.assertEqual(builds.check(self.root, "v" + preview)[1], [])
        self.assertEqual(builds.check(self.root)[1], [])  # without a tag the update manifest names the version
        self.assertTrue(builds.check(self.root, "v1.2.3-preview.3")[1])
        app = self.root / f"eaw-revised-v{preview}-macos-arm64.zip"
        for label, problems in ((preview, 0), ("1.2.3", 1)):  # the published v0.3.16-preview.2 Mac app was the second case
            with zipfile.ZipFile(app, "w") as archive:
                archive.writestr("top/eawr_mods_service", binary(OTHER, label))
            builds.update_manifest.write_macos(app, self.root, "v" + preview, OTHER)
            found = builds.check(self.root)[1]
            self.assertEqual(len(found), problems, found)
        self.assertIn("calls itself 1.2.3, not 1.2.3-preview.2", found[0])
        app.unlink()
        (self.root / builds.MAC_MANIFEST).unlink()
        self.release(binary(ONE), binary(ONE))
        self.manifest(builds.MANIFESTS[0], ONE, preview)
        self.assertEqual(len(builds.check(self.root)[1]), 2)  # both archives
        self.manifest(builds.MANIFESTS[0], ONE)
        self.assertEqual(len(builds.check(self.root, "v" + preview)[1]), 3)  # and the update feed

    def test_the_mac_app_is_its_own_build(self):
        """The public job builds it from the public tag, another commit than the pool's (it meets only Macs of that zip)."""
        folder = self.release(binary(ONE), binary(ONE))
        app = folder / "eaw-revised-v1.2.3-macos-arm64.zip"
        service = "top/EAWR.app/Contents/Resources/eawr_mods_service"
        dylib = "top/EAWR.app/Contents/Resources/project/bin/libeawr_viewer.macos.template_release.arm64.dylib"
        for name, members, code in (("another commit", {service: binary(OTHER), dylib: binary(OTHER)}, 0),
                                    ("two builds inside", {service: binary(OTHER), dylib: binary(ONE)}, 1),
                                    ("no identity", {service: b"none", dylib: binary(OTHER)}, 1),
                                    ("changed tree", {service: binary(OTHER, extra="+dirty")}, 1)):
            with self.subTest(name):
                with zipfile.ZipFile(app, "w") as archive:
                    for member, data in members.items():
                        archive.writestr(member, data)
                builds.update_manifest.write_macos(app, folder, "v1.2.3", OTHER)
                self.assertEqual(bool(builds.check(folder)[1]), bool(code), builds.check(folder)[1])

    def test_the_mac_app_and_its_manifest_come_together(self):
        folder = self.release(binary(ONE), binary(ONE))
        app = folder / "eaw-revised-v1.2.3-macos-arm64.zip"
        sidecar = folder / builds.MAC_MANIFEST

        def pack(note: bytes = b"") -> None:
            with zipfile.ZipFile(app, "w") as archive:
                archive.writestr("top/eawr_mods_service", binary(OTHER))
                archive.writestr("top/note", note)

        pack()
        self.assertIn("is missing", builds.check(folder)[1][0])
        builds.update_manifest.write_macos(app, folder, "v1.2.3", OTHER)
        self.assertEqual(builds.check(folder)[1], [])
        pack(b"packed again")
        self.assertEqual(builds.check(folder)[1], [f"{sidecar.name} does not describe {app.name}"])
        builds.update_manifest.write_macos(app, folder, "v1.2.3", ONE)
        self.assertIn(f"build_id {ONE} is not the build of {app.name}", builds.check(folder)[1][0])
        app.unlink()
        self.assertEqual(builds.check(folder)[1], [f"{sidecar.name} has no Mac app beside it"])
        pack()
        sidecar.write_text("[]", encoding="utf-8")
        self.assertEqual(len(builds.check(folder)[1]), 1)

    def test_a_manifest_of_another_commit_fails(self):
        _, problems = builds.check(self.release(binary(ONE), binary(ONE), OTHER))
        self.assertEqual(len(problems), 1)
        self.assertIn(f"{builds.MANIFESTS[0]}: build_id {OTHER} is not the build of", problems[0])

    def test_a_missing_manifest_fails(self):
        self.release(binary(ONE), binary(ONE))
        (self.root / builds.MANIFESTS[0]).unlink()
        self.assertIn(f"{builds.MANIFESTS[0]} is missing", builds.check(self.root)[1])

    def test_the_linux_manifest_and_the_appimage_come_together(self):
        self.release(binary(ONE), binary(ONE))
        read = [("game/eawr_mods_service", binary(ONE))]
        linux = builds.LINUX_MANIFEST
        self.manifest(linux, ONE)
        with mock.patch.object(builds, "archive_files", return_value=read):
            self.assertEqual(builds.check(self.root)[1], [f"{linux} has no AppImage beside it"])
            (self.root / "game.AppImage").write_bytes(b"")
            self.assertEqual(builds.check(self.root)[1], [])
            self.manifest(linux, OTHER)
            self.assertEqual(len(builds.check(self.root)[1]), 1)
            (self.root / linux).unlink()
            self.assertEqual(builds.check(self.root)[1], [f"{linux} is missing"])
            (self.root / "game.AppImage").unlink()
            self.assertEqual(builds.check(self.root)[1], [])

    def test_changed_tree_missing_identity_and_empty_folder_fail(self):
        _, problems = builds.check(self.release(binary(ONE, extra="+dirty"), b"none"))
        self.assertTrue(any("changed tree" in problem for problem in problems))
        self.assertTrue(any("carries 0 build identities" in problem for problem in problems))
        with tempfile.TemporaryDirectory() as empty:
            self.assertTrue(builds.check(Path(empty))[1])

    def test_an_unreadable_image_is_an_error(self):
        self.release(binary(ONE), binary(ONE))
        (self.root / "game.AppImage").write_bytes(b"not an image")
        self.assertEqual(self.run_main(), 2)

    @unittest.skipUnless(shutil.which("mksquashfs") and shutil.which("unsquashfs"), "squashfs-tools required")
    def test_an_appimage_is_read(self):
        content = self.root / "content"
        content.mkdir()
        (content / "eawr_mods_service").write_bytes(binary(OTHER))
        subprocess.run(["mksquashfs", str(content), str(self.root / "fs"), "-quiet", "-no-progress"], check=True,
                       stdout=subprocess.DEVNULL)
        self.release(binary(ONE), binary(ONE))
        (self.root / "game.AppImage").write_bytes(elf_image((self.root / "fs").read_bytes()))
        lines, problems = builds.check(self.root)
        self.assertIn(f"game.AppImage: 1.2.3+{OTHER}+gcsync2", lines)
        self.assertTrue(any("cannot join each other" in problem for problem in problems))


    def appimage_without_unsquashfs(self, platform: str):
        self.release(binary(ONE), binary(ONE))
        (self.root / "game.AppImage").write_bytes(elf_image(b"hsqs" + bytes(60)))

        def unpack(image, work, folder):
            self.assertEqual(image.name, "game.AppImage")
            (folder).mkdir()
            (folder / "eawr_mods_service").write_bytes(binary(OTHER))

        stack = contextlib.ExitStack()
        stack.enter_context(mock.patch.object(builds.shutil, "which", return_value=None))
        stack.enter_context(mock.patch.object(builds.sys, "platform", platform))
        stack.enter_context(mock.patch.object(builds, "extract_appimage", side_effect=unpack))
        return stack

    def test_linux_without_squashfs_tools_unpacks_the_appimage_itself(self):
        with self.appimage_without_unsquashfs("linux"):
            lines, problems = builds.check(self.root)
        self.assertIn(f"game.AppImage: 1.2.3+{OTHER}+gcsync2", lines)
        self.assertTrue(any("cannot join each other" in problem for problem in problems))

    def test_another_system_without_squashfs_tools_says_what_to_install(self):
        with self.appimage_without_unsquashfs("win32"), self.assertRaisesRegex(ValueError, "install squashfs-tools"):
            builds.check(self.root)

    def test_extract_appimage_runs_a_copy_and_leaves_the_release_folder_alone(self):
        image = self.root / "game.AppImage"
        image.write_bytes(b"image")
        work = self.root / "work"
        work.mkdir()

        def run(command, **kwargs):
            self.assertEqual(Path(command[0]), work / "image.AppImage")
            self.assertEqual(command[1:], ["--appimage-extract"])
            (Path(kwargs["cwd"]) / "squashfs-root").mkdir()
            return mock.Mock(returncode=0)

        with mock.patch.object(builds.subprocess, "run", side_effect=run):
            builds.extract_appimage(image, work, work / "image")
        self.assertTrue((work / "image").is_dir())
        self.assertEqual(sorted(path.name for path in self.root.iterdir() if path.name.startswith("squashfs")), [])


if __name__ == "__main__":
    unittest.main()
