"""The Steam stand-in (eawr_steam_start.exe as runme2.exe): which program it starts and with what, on synthetic files.

The fake runtime stands in for both EAWR.exe and the kept original game; its record says which one ran.
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from launcher_smoke import ALLOWED_IMPORTS, read_imports


# A start that goes nowhere ends at once; one still running after this is a chain of stand-ins.
CHAIN_SECONDS = 5


def main():
    stand_in, fake = map(Path, sys.argv[1:])
    imports, subsystem, machine = read_imports(stand_in)
    assert subsystem == 2, f"expected Windows GUI subsystem, got {subsystem}"
    assert machine == 0x8664
    assert imports <= ALLOWED_IMPORTS, imports - ALLOWED_IMPORTS
    assert b"EAWR-STEAM-STANDIN-1" in stand_in.read_bytes(), "the launcher recognises the stand-in by this text"

    with tempfile.TemporaryDirectory(prefix="steam-start-") as temporary:
        root = Path(temporary)
        game = root / "game folder ü"
        kit = root / "kit ü"
        (game / "corruption").mkdir(parents=True)
        kit.mkdir()
        shutil.copyfile(stand_in, game / "runme2.exe")
        shutil.copyfile(fake, game / "runme2.eawr-original.exe")
        shutil.copyfile(fake, kit / "EAWR.exe")
        library = game / "corruption" / "steam_api64.dll"
        library.write_bytes(b"made-up bytes")
        settings = game / "runme2.eawr.json"
        record = root / "record.json"

        def run(*arguments, exit_code=0):
            record.unlink(missing_ok=True)
            env = dict(os.environ, EAWR_FAKE_GODOT_RECORD=str(record), EAWR_FAKE_GODOT_EXIT=str(exit_code),
                       EAWR_STEAM_NO_DIALOG="1")
            env.pop("EAWR_STEAM_API", None)
            done = subprocess.run([str(game / "runme2.exe"), *arguments], cwd=root, env=env, timeout=30)
            data = json.loads(record.read_text(encoding="utf-8")) if record.exists() else None
            return done.returncode, data

        def expect_eawr(data, *arguments):
            assert data["argv"] == [str(kit / "EAWR.exe"), "--mods", "--game-root", str(game), *arguments], data
            assert Path(data["cwd"]) == kit, data
            assert data["steam_api"] == str(library), data

        def expect_original(data, *arguments):
            assert data["argv"] == [str(game / "runme2.eawr-original.exe"), *arguments], data
            assert Path(data["cwd"]) == game, data
            assert data["steam_api"] == "", data

        settings.write_text(json.dumps({"eawr": str(kit / "EAWR.exe")}), encoding="utf-8")
        code, data = run(exit_code=7)
        assert code == 7, code
        expect_eawr(data)

        # Steam's arguments follow the game folder unchanged, mods included: the start always opens EAWR.
        for arguments in (("STEAMMOD=123",), ("-windowed", "ModPath=Mods\\my mod"), ("-windowed",), ("-windowed", "-x=a b", "quote\"d", "trail\\", "\u00fc", "")):
            expect_eawr(run(*arguments)[1], *arguments)

        # EAWR deleted, or no readable settings: the original game, with the same arguments.
        for text in (json.dumps({"eawr": str(root / "gone" / "EAWR.exe")}), "{", None):
            if text is None:
                settings.unlink()
            else:
                settings.write_text(text, encoding="utf-8")
            for arguments in ((), ("STEAMMOD=123",), ("-windowed", "ModPath=Mods\\my mod")):
                expect_original(run(*arguments)[1], *arguments)

        # A stand-in is never started, neither as the kept original nor as EAWR: an error, not a chain without end.
        # The kept original here is another version of the stand-in.
        original = game / "runme2.eawr-original.exe"
        other_version = stand_in.read_bytes().replace(b"EAWR-STEAM-STANDIN-1", b"EAWR-STEAM-STANDIN-9")

        def run_without_chain(*arguments):
            record.unlink(missing_ok=True)
            env = dict(os.environ, EAWR_FAKE_GODOT_RECORD=str(record), EAWR_STEAM_NO_DIALOG="1")
            started = subprocess.Popen([str(game / "runme2.exe"), *arguments], cwd=root, env=env)
            try:
                return started.wait(timeout=CHAIN_SECONDS)
            except subprocess.TimeoutExpired:
                # Break the chain: the next stand-in finds nothing to start, and every waiting one ends.
                settings.unlink(missing_ok=True)
                original.replace(game / "chain-stopped.bin")
                started.wait(timeout=60)
                raise AssertionError(f"a stand-in kept starting stand-ins ({arguments})") from None

        original.write_bytes(other_version)
        assert run_without_chain("STEAMMOD=1") == 2
        assert not record.exists()
        settings.write_text(json.dumps({"eawr": str(kit / "EAWR.exe")}), encoding="utf-8")
        expect_eawr(run()[1])  # EAWR is still there, so a plain start is not affected
        settings.write_text(json.dumps({"eawr": str(game / "runme2.exe")}), encoding="utf-8")
        assert run_without_chain() == 2
        settings.unlink()
        assert run_without_chain() == 2

        # Nothing to start: an error, never a loop back into itself.
        original.unlink()
        code, data = run()
        assert code == 2 and data is None, (code, data)
    return 0


if __name__ == "__main__":
    sys.exit(main())
