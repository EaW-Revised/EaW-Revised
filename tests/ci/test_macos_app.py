"""The macOS app packager's own rules (tools/release/macos_app.py): the bundle's entry, its Info.plist, the version it
shows, the portability, identity and Revised-layer checks, the project copy and the game-file refusal. Packing a real app
needs macOS and the built binaries; that is checked by hand."""
import json
import os
import plistlib
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/release"))
import macos_app  # noqa: E402

ENTRY_SCRIPT_TIMEOUT_SECONDS = 10


class BundleVersionTest(unittest.TestCase):
    def test_keeps_the_numeric_part(self) -> None:
        self.assertEqual(macos_app.bundle_version("v0.3.13-preview.1"), "0.3.13")
        self.assertEqual(macos_app.bundle_version("0.3.2g"), "0.3.2")
        self.assertEqual(macos_app.bundle_version("1.2.3.4"), "1.2.3")

    def test_refuses_a_version_without_a_number(self) -> None:
        with self.assertRaises(ValueError):
            macos_app.bundle_version("preview")


class InfoPlistTest(unittest.TestCase):
    def test_names_the_entry_script_and_the_floor(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            contents = Path(folder)
            macos_app.write_info_plist(contents, "v0.3.13")
            with (contents / "Info.plist").open("rb") as stream:
                info = plistlib.load(stream)
        self.assertEqual(info["CFBundleExecutable"], macos_app.APP_NAME)
        self.assertEqual(info["CFBundleShortVersionString"], "0.3.13")
        self.assertEqual(info["LSMinimumSystemVersion"], macos_app.MINIMUM_MACOS_VERSION)
        self.assertEqual(info["LSArchitecturePriority"], [macos_app.ARCHITECTURE])


@unittest.skipUnless(os.name == "posix", "POSIX shell required")
class EntryScriptTest(unittest.TestCase):
    def run_entry(self, *arguments: str, through_link: bool = False) -> list[str]:
        """The arguments the entry script hands to a stand-in eawr beside it, run directly or through a link elsewhere."""
        with tempfile.TemporaryDirectory() as folder:
            player = Path(folder) / "MacOS"
            player.mkdir()
            entry = player / macos_app.APP_NAME
            shutil.copyfile(macos_app.ENTRY_SCRIPT, entry)
            entry.chmod(macos_app.EXECUTABLE_MODE)
            if through_link:
                link = Path(folder) / "eaw-revised"
                link.symlink_to(entry)
                entry = link
            record = player / "arguments"
            native = player / "eawr"
            native.write_text('#!/bin/sh\nprintf "%s\\n" "$@" > "$ARGUMENT_RECORD"\n')
            native.chmod(macos_app.EXECUTABLE_MODE)
            result = subprocess.run([str(entry), *arguments], env=dict(os.environ, ARGUMENT_RECORD=str(record)),
                                    capture_output=True, text=True, timeout=ENTRY_SCRIPT_TIMEOUT_SECONDS)
            self.assertEqual(result.returncode, 0, result.stderr)
            return record.read_text().splitlines()

    def test_opens_the_mod_manager_by_default(self) -> None:
        self.assertEqual(self.run_entry("--game-root", "/games/FoC"), ["--mods", "--game-root", "/games/FoC"])

    def test_play_starts_the_game(self) -> None:
        self.assertEqual(self.run_entry("--play", "--choose-game"), ["--choose-game"])

    def test_keeps_an_argument_with_spaces_whole(self) -> None:
        self.assertEqual(self.run_entry("--play", "--game-root", "/Games/EaW Gold"), ["--game-root", "/Games/EaW Gold"])

    def test_finds_eawr_when_run_through_a_link(self) -> None:
        self.assertEqual(self.run_entry("--play", "--choose-game", through_link=True), ["--choose-game"])

    def test_play_counts_only_as_the_first_argument(self) -> None:
        self.assertEqual(self.run_entry("--choose-game", "--play"), ["--mods", "--choose-game", "--play"])


def fake_binary_tools(lipo_archs: str, libraries: list[str], floors: list[str]) -> mock.Mock:
    """A subprocess.run stand-in answering lipo -archs, otool -L and otool -l for a binary named eawr."""
    def run(command: list[str], **_: object) -> subprocess.CompletedProcess[str]:
        if command[0] == "lipo":
            output = lipo_archs
        elif command[1] == "-L":
            output = "eawr:\n" + "".join(f"\t{library} (compatibility version 1.0.0)\n" for library in libraries)
        else:
            output = "".join(f"    minos {floor}\n" for floor in floors)
        return subprocess.CompletedProcess(command, 0, stdout=output)
    return mock.Mock(side_effect=run)


class PortableBinaryTest(unittest.TestCase):
    SYSTEM_LIBRARIES = ["/usr/lib/libc++.1.dylib", "/System/Library/Frameworks/Foundation.framework/Foundation"]

    def check(self, lipo_archs: str = "arm64", libraries: list[str] | None = None, floors: tuple[str, ...] = ("14.0",)) -> None:
        stand_in = fake_binary_tools(lipo_archs, self.SYSTEM_LIBRARIES if libraries is None else libraries, list(floors))
        with mock.patch.object(macos_app.subprocess, "run", stand_in):
            macos_app.require_portable_binary(Path("eawr"))

    def test_accepts_a_system_only_arm64_binary(self) -> None:
        self.check()
        self.check(lipo_archs="x86_64 arm64", floors=("13.0",))

    def test_accepts_a_dylibs_own_install_name(self) -> None:
        self.check(libraries=["@rpath/eawr", *self.SYSTEM_LIBRARIES])

    def test_refuses_homebrew_libcxx(self) -> None:
        with self.assertRaisesRegex(ValueError, "Apple clang"):
            self.check(libraries=["/opt/homebrew/opt/llvm/lib/c++/libc++.1.dylib"])

    def test_refuses_a_newer_or_unknown_macos_floor(self) -> None:
        for floors in (("15.0",), ("14.0", "14.1"), ()):
            with self.subTest(floors=floors), self.assertRaises(ValueError):
                self.check(floors=floors)

    def test_refuses_an_intel_only_binary(self) -> None:
        with self.assertRaisesRegex(ValueError, "x86_64"):
            self.check(lipo_archs="x86_64")


class BuildIdentityTest(unittest.TestCase):
    COMMIT = "a" * 40

    def check(self, embedded: bytes, is_required: bool = True) -> None:
        with tempfile.TemporaryDirectory() as folder:
            binary = Path(folder) / "eawr_mods_service"
            binary.write_bytes(b"\0header\0" + embedded + b"\0tail")
            macos_app.require_build_identity(binary, self.COMMIT, is_required)

    def test_accepts_the_packaged_commit(self) -> None:
        self.check(f"0.3.13+{self.COMMIT}+gcsync2".encode())

    def test_refuses_another_commit_or_a_dirty_tree(self) -> None:
        for identity in (f"0.3.13+{'b' * 40}+gcsync2", f"0.3.13+{self.COMMIT}+dirty+gcsync2"):
            with self.subTest(identity=identity), self.assertRaises(ValueError):
                self.check(identity.encode())

    def test_a_required_binary_must_embed_one(self) -> None:
        self.check(b"no identity here", is_required=False)
        with self.assertRaises(ValueError):
            self.check(b"no identity here")


class EnginePinTest(unittest.TestCase):
    def test_the_pinned_engine_is_in_engine_pins(self) -> None:
        self.assertRegex(macos_app.pinned_engine_sha256(), r"^[0-9a-f]{64}$")


class RevisedLayerTest(unittest.TestCase):
    def layer_with_wrong_bytes(self, folder: Path) -> Path:
        """A layer holding one file the real manifest names, with the wrong bytes."""
        manifest = json.loads(macos_app.REVISED_LAYER_MANIFEST.read_text(encoding="utf-8"))
        name = sorted(manifest["files"])[0]
        layer = folder / "layer"
        (layer / name).parent.mkdir(parents=True)
        (layer / name).write_bytes(b"not the reviewed bytes")
        return layer

    def test_refuses_a_layer_that_differs_from_the_manifest(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaisesRegex(ValueError, "differs"):
                macos_app.require_reviewed_revised_layer(self.layer_with_wrong_bytes(Path(folder)))

    def test_refuses_an_empty_or_missing_layer(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            for layer in (Path(folder), Path(folder) / "missing"):
                with self.subTest(layer=layer), self.assertRaises(ValueError):
                    macos_app.require_reviewed_revised_layer(layer)

    @unittest.skipUnless(os.name == "posix", "symlinks need POSIX here")
    def test_refuses_a_symlink(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            layer = self.layer_with_wrong_bytes(Path(folder))
            (layer / "Data/elsewhere.wav").symlink_to(Path(folder) / "outside.wav")
            with self.assertRaisesRegex(ValueError, "symlinks"):
                macos_app.require_reviewed_revised_layer(layer)


@unittest.skipUnless(shutil.which("git"), "git required")
class ViewerProjectCopyTest(unittest.TestCase):
    def test_copies_committed_files_and_the_extension_only(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            project = Path(folder) / "project"
            (project / "bin").mkdir(parents=True)
            (project / ".gitignore").write_text("bin/\ncommon/\n")
            (project / "project.godot").write_text("[application]\n")
            subprocess.run(["git", "-C", str(project), "init", "-q"], check=True)
            subprocess.run(["git", "-C", str(project), "add", "."], check=True)
            extension = project / "bin/libeawr_viewer.dylib"
            extension.write_bytes(b"extension")
            (project / "bin/libeawr_viewer.dll").write_bytes(b"other platform")
            (project / "common").mkdir()
            (project / "common/local.eawr-replay").write_bytes(b"ignored")
            (project / "untracked.json").write_text("{}")
            target = Path(folder) / "staged"
            macos_app.copy_viewer_project(project, extension, target)
            copied = sorted(path.relative_to(target).as_posix() for path in target.rglob("*") if path.is_file())
        self.assertEqual(copied, [".gitignore", "bin/libeawr_viewer.dylib", "project.godot"])


class GameFileRefusalTest(unittest.TestCase):
    def test_refuses_a_font_but_not_the_managers_own_image(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            player = Path(folder)
            (player / "launcher").mkdir()
            (player / "launcher/revised-logo.tga").write_bytes(b"manager image")
            macos_app.reject_game_files(player, frozenset({"launcher/revised-logo.tga"}))
            (player / "fonts.ttf").write_bytes(b"font")
            with self.assertRaises(ValueError):
                macos_app.reject_game_files(player, frozenset({"launcher/revised-logo.tga"}))

    def test_refuses_import_leftovers_symbols_and_the_game_executable(self) -> None:
        for name in ("~libeawr_viewer.dylib", "eawr.pdb", "StarWarsG.EXE"):
            with self.subTest(name=name), tempfile.TemporaryDirectory() as folder:
                (Path(folder) / name).write_bytes(b"leftover")
                with self.assertRaises(ValueError):
                    macos_app.reject_game_files(Path(folder), frozenset())


if __name__ == "__main__":
    unittest.main()
