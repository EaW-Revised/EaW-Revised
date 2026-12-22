"""The Mac app's own rules (tools/release/macos_app.py): what a player's Mac can load, Info.plist, the entry script, the
project files and the game-file refusal. The packed app is tested in test_package_release.py, a real one by the public
repository's Mac job. Most cases follow the tests molosat wrote for the public repository's earlier macOS packager."""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/release"))
import macos_app  # noqa: E402

ENTRY_TIMEOUT_SECONDS = 10


class FolderTest(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.folder = Path(temporary.name)


class InfoPlistTest(unittest.TestCase):
    def test_version_is_at_most_three_numbers(self) -> None:
        for version, shown in (("v0.3.16-preview.1", "0.3.16"), ("0.3.2g", "0.3.2"), ("v0.3.14.2", "0.3.14"), ("0.1", "0.1")):
            with self.subTest(version=version):
                self.assertEqual(macos_app.bundle_version(version), shown)
        with self.assertRaisesRegex(ValueError, "must start with a number"):
            macos_app.bundle_version("preview")

    def test_names_the_entry_the_floor_and_the_architecture(self) -> None:
        info = macos_app.info_plist("v0.3.16-preview.1", "start")
        self.assertEqual(info["CFBundleExecutable"], "start")
        self.assertEqual((info["CFBundleShortVersionString"], info["CFBundleVersion"]), ("0.3.16", "0.3.16"))
        self.assertEqual(info["LSMinimumSystemVersion"], "14.0")
        self.assertEqual(info["LSArchitecturePriority"], ["arm64"])


@unittest.skipUnless(os.name == "posix", "POSIX shell required")
class StartScriptTest(FolderTest):
    def start(self, *arguments: str, through_link: bool = False) -> list[str]:
        """What the entry script hands to a stand-in EAWR beside it."""
        programs = self.folder / "EAWR app" / "MacOS"
        programs.mkdir(parents=True)
        entry, native, record = programs / "start", programs / "EAWR", self.folder / "arguments"
        entry.write_text(macos_app.START_SCRIPT, encoding="utf-8", newline="\n")
        native.write_text('#!/bin/sh\nprintf "%s\\n" "$@" > "$ARGUMENT_RECORD"\n', encoding="utf-8", newline="\n")
        for program in (entry, native):
            program.chmod(0o755)
        if through_link:
            link = self.folder / "eawr"
            link.symlink_to(entry)
            entry = link
        result = subprocess.run([str(entry), *arguments], env=dict(os.environ, ARGUMENT_RECORD=str(record)),
                                capture_output=True, text=True, timeout=ENTRY_TIMEOUT_SECONDS, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        return record.read_text(encoding="utf-8").splitlines()

    def test_opens_the_manager(self) -> None:
        self.assertEqual(self.start("--game-root", "/Games/EaW Gold"), ["--mods", "--game-root", "/Games/EaW Gold"])

    def test_play_starts_the_game(self) -> None:
        self.assertEqual(self.start("--play", "--game-root", "/Games/EaW Gold"), ["--game-root", "/Games/EaW Gold"])

    def test_play_counts_only_as_the_first_argument(self) -> None:
        self.assertEqual(self.start("--choose-game", "--play"), ["--mods", "--choose-game", "--play"])

    def test_finds_the_app_through_a_link(self) -> None:
        self.assertEqual(self.start("--play", "--choose-game", through_link=True), ["--choose-game"])


class PortableBinaryTest(unittest.TestCase):
    SYSTEM = ("/usr/lib/libc++.1.dylib", "/System/Library/Frameworks/Cocoa.framework/Versions/A/Cocoa")

    def check(self, architectures: str = "arm64", libraries: tuple[str, ...] = SYSTEM, floors: tuple[str, ...] = ("14.0",),
              code: int = 0) -> None:
        def run(command: list[str], **_: object) -> SimpleNamespace:
            if command[0] == "lipo":
                output = architectures
            elif command[1] == "-L":
                output = "eawr:\n" + "".join(f"\t{name} (compatibility version 1.0.0)\n" for name in libraries)
            else:
                output = "".join(f"    minos {floor}\n" for floor in floors)
            return SimpleNamespace(returncode=code, stdout=output, stderr="not an object file")

        with patch.object(macos_app.subprocess, "run", side_effect=run):
            macos_app.require_portable_binaries([Path("eawr")])

    def test_accepts_what_a_players_mac_can_load(self) -> None:
        self.check()
        self.check(architectures="x86_64 arm64", floors=("13.0",))
        self.check(libraries=("@rpath/eawr", *self.SYSTEM))  # a library's own install name

    def test_refuses_what_it_cannot(self) -> None:
        for refused, message in (({"architectures": "x86_64"}, "x86_64, not arm64"),
                                 ({"libraries": ("/opt/homebrew/opt/llvm/lib/c++/libc++.1.dylib",)}, "Homebrew"),
                                 ({"libraries": ("@rpath/libother.dylib",)}, "Homebrew"),
                                 ({"floors": ("15.0",)}, "newer than"),
                                 ({"floors": ("14.0", "14.1")}, "newer than"),
                                 ({"floors": ()}, "unknown"),
                                 ({"code": 1}, "lipo failed")):
            with self.subTest(refused=refused), self.assertRaisesRegex(ValueError, message):
                self.check(**refused)

    @unittest.skipUnless(sys.platform == "darwin", "Apple's lipo and otool required")
    def test_reads_the_real_tools(self) -> None:
        """/bin/sh is a universal program that loads only system libraries and names the macOS it came with."""
        with patch.object(macos_app, "MINIMUM_VERSION", "999.0"), patch.object(macos_app, "ARCHITECTURE", "arm64e"):
            macos_app.require_portable_binaries([Path("/bin/sh")])
        with patch.object(macos_app, "MINIMUM_VERSION", "1.0"), patch.object(macos_app, "ARCHITECTURE", "arm64e"), \
             self.assertRaisesRegex(ValueError, "newer than"):
            macos_app.require_portable_binaries([Path("/bin/sh")])


@unittest.skipUnless(shutil.which("git"), "git required")
class ProjectFilesTest(FolderTest):
    def test_committed_and_built_files_only(self) -> None:
        project = self.folder / "project"
        for name in ("bin/libeawr_viewer.dylib", "bin/libeawr_viewer.dll", "common/local.eawr-replay", "untracked.json",
                     "ui/panel ö.json", *macos_app.BUILT_PROJECT_FILES):
            (project / name).parent.mkdir(parents=True, exist_ok=True)
            (project / name).write_bytes(b"x")
        (project / ".gitignore").write_text("bin/\ncommon/\n", encoding="utf-8")
        for command in (["init", "-q"], ["add", ".gitignore", "ui"]):
            subprocess.run(["git", "-C", str(project), *command], check=True)
        extension = project / "bin/libeawr_viewer.dylib"
        self.assertEqual([path.as_posix() for path in macos_app.project_files(project, extension)],
                         [".gitignore", "bin/libeawr_viewer.dylib", *macos_app.BUILT_PROJECT_FILES, "ui/panel ö.json"])
        (project / "common/scene.json").unlink()
        with self.assertRaisesRegex(FileNotFoundError, "common/scene.json"):
            macos_app.project_files(project, extension)

    def test_names_every_file_the_build_adds(self) -> None:
        """A file a later change makes the viewer's build write into the project must be named here too, or the app lacks it."""
        build = (ROOT / "apps/viewer/CMakeLists.txt").read_text(encoding="utf-8")
        copied = re.findall(r'"\$\{CMAKE_CURRENT_LIST_DIR\}/project/([^"$]+\.[^"$/]+)"\s+COPYONLY', build)
        self.assertEqual(sorted(copied), sorted(macos_app.BUILT_PROJECT_FILES))

    def test_refuses_a_folder_without_a_checkout(self) -> None:
        with patch.dict(os.environ, {"GIT_CEILING_DIRECTORIES": str(self.folder.parent.resolve())}), \
             self.assertRaisesRegex(ValueError, "git checkout"):
            macos_app.project_files(self.folder, self.folder / "bin/libeawr_viewer.dylib")


class GameFileTest(FolderTest):
    SUFFIXES = (".tga", ".ttf", ".meg")

    def test_refuses_game_files_but_not_our_own_art(self) -> None:
        art = self.folder / "launcher.tga"
        art.write_bytes(b"our art")
        macos_app.reject_game_files(self.folder, self.SUFFIXES, [art])
        for name in ("font.TTF", "StarWarsG.EXE", "other.tga"):
            with self.subTest(name=name):
                (self.folder / name).write_bytes(b"game")
                with self.assertRaisesRegex(ValueError, "forbidden payload"):
                    macos_app.reject_game_files(self.folder, self.SUFFIXES, [art])
                (self.folder / name).unlink()


if __name__ == "__main__":
    unittest.main()
