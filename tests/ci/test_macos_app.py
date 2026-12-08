"""The macOS app packager's own rules (tools/release/macos_app.py): the bundle's entry, its Info.plist, the version it
shows and the game-file refusal. Packing a real app needs macOS and the built binaries; that is checked by hand."""
import os
import plistlib
import shutil
import subprocess
import sys
import tempfile
import unittest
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


@unittest.skipUnless(os.name == "posix", "POSIX shell required")
class EntryScriptTest(unittest.TestCase):
    def run_entry(self, *arguments: str) -> list[str]:
        """The arguments the entry script hands to a stand-in eawr beside it."""
        with tempfile.TemporaryDirectory() as folder:
            player = Path(folder)
            entry = player / macos_app.APP_NAME
            shutil.copyfile(macos_app.ENTRY_SCRIPT, entry)
            entry.chmod(macos_app.EXECUTABLE_MODE)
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


if __name__ == "__main__":
    unittest.main()
