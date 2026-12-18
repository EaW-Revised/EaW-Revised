#!/usr/bin/env python3
"""Build the Windows installer from a release's Windows player zip (docs/releasing.md, "Windows installer").

    python tools/release/build_installer.py <eaw-revised-<tag>-windows-x64-player.zip> --out <dir> [--makensis <exe>]

Writes <dir>/eaw-revised-<tag>-windows-x64-setup.exe, which installs exactly the files of the zip's player folder per
user. It needs NSIS 3.08 or newer (`makensis` on PATH, or --makensis); NSIS runs on Windows and Linux. The result is
unsigned: a signed release builds it with `sign_release.py installer`, from the signed player zip.
"""
from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path, PurePosixPath

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tools" / "common"))
import hidden_console  # noqa: E402

hidden_console.install()

SCRIPT = HERE / "installer" / "eawr-setup.nsi"
ICON = ROOT / "tools" / "revised_icon" / "revised.ico"
PLAYER_ZIP = re.compile(r"eaw-revised-(?P<tag>v?(?P<version>[A-Za-z0-9.+-]+?))-windows-x64-player\.zip")
VERSION = re.compile(r"(\d+)\.(\d+)\.(\d+)(?:\.(\d+))?(?:-[0-9A-Za-z.+-]+)?")
# What Revised Launcher.exe itself requires of its folder (apps/launcher/src/mods_start.cpp), and the updater's entry.
MAX_PATH = 260
UPDATES_PREFIX = 40  # len("updates\\versions\\") + a version name + a backslash, rounded up
REQUIRED = ("EAWR.exe", "Revised Launcher.exe", "eawr_mods_service.exe", "launcher/project.godot")


class InstallerError(RuntimeError):
    pass


def setup_name(player_zip: str) -> str:
    match = PLAYER_ZIP.fullmatch(player_zip)
    if not match:
        raise InstallerError(f"{player_zip}: not a Windows player zip name (eaw-revised-<tag>-windows-x64-player.zip)")
    return f"eaw-revised-{match['tag']}-windows-x64-setup.exe"


def versions(player_zip: str, override: str = "") -> tuple[str, str]:
    """(version text, four-number version) of a player zip."""
    setup_name(player_zip)
    version = override or PLAYER_ZIP.fullmatch(player_zip)["version"]
    match = VERSION.fullmatch(version)
    if not match:
        raise InstallerError(f"{version!r} is not a release version")
    return version, ".".join(part or "0" for part in match.groups())


def extract(player_zip: Path, into: Path) -> list[str]:
    """Extract the single top folder of a player zip into `into`; the relative paths of its files."""
    with zipfile.ZipFile(player_zip) as archive:
        entries = [entry for entry in archive.infolist() if not entry.is_dir()]
        tops = {entry.filename.split("/", 1)[0] for entry in entries}
        if len(tops) != 1:
            raise InstallerError(f"{player_zip.name}: expected exactly one top-level folder")
        files = []
        for entry in entries:
            path = PurePosixPath(entry.filename)
            if (path.is_absolute() or ".." in path.parts or "\\" in entry.filename or ":" in entry.filename
                    or len(path.parts) < 2):
                raise InstallerError(f"{player_zip.name}: unsafe entry {entry.filename!r}")
            rel = "/".join(path.parts[1:])
            target = into / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            with archive.open(entry) as source, target.open("wb") as out:
                shutil.copyfileobj(source, out, 1 << 20)
            files.append(rel)
    present = {name.lower() for name in files}
    missing = [name for name in REQUIRED if name.lower() not in present]
    if missing:
        raise InstallerError(f"{player_zip.name}: not a player folder, it has no {', '.join(missing)}")
    if "uninstall.exe" in present or any(name.startswith("updates/") for name in present):
        raise InstallerError(f"{player_zip.name}: holds uninstall.exe or updates/, which belong to an installation")
    return sorted(files)


def _quote(rel: str) -> str:
    if any(c in rel for c in '"\r\n'):
        raise InstallerError(f"file name not usable in the installer script: {rel!r}")
    return '"$INSTDIR\\' + rel.replace("/", "\\").replace("$", "$$") + '"'


def files_include(files: list[str], uninstaller_command: str = "") -> str:
    """The generated NSIS include: what to delete on uninstall and, when given, the command that signs the uninstaller."""
    folders: set[str] = set()
    for rel in files:
        parts = rel.split("/")[:-1]
        folders.update("/".join(parts[:depth]) for depth in range(1, len(parts) + 1))
    # Windows stops at 260 characters; the launcher later adds updates\versions\<version>\ (at most 40) below the folder.
    longest = max((len(rel) for rel in files), default=0)
    lines = [f"!define MAX_INSTDIR {MAX_PATH - 1 - UPDATES_PREFIX - longest}",
             "!macro EAWR_DELETE_FILES", *(f"  Delete {_quote(rel)}" for rel in files), "!macroend",
             "!macro EAWR_DELETE_FOLDERS",
             *(f"  RMDir {_quote(folder)}" for folder in sorted(folders, key=lambda f: (-f.count("/"), f))),
             "!macroend"]
    if uninstaller_command:
        if "'" in uninstaller_command:
            raise InstallerError("the uninstaller signing command must not contain a single quote")
        # NSIS replaces %1 with the uninstaller it is about to embed, and stops when the command fails.
        lines.append(f"!uninstfinalize '{uninstaller_command}' = 0")
    return "\n".join(lines) + "\n"


def find_makensis(given: str = "") -> str:
    found = given or shutil.which("makensis")
    if not found:
        raise InstallerError("makensis (NSIS 3.08 or newer) is not on PATH; pass --makensis")
    return found


def build(player_zip: Path, out_dir: Path, makensis: str = "", uninstaller_command: str = "", version: str = "",
          env: dict[str, str] | None = None) -> Path:
    name = setup_name(player_zip.name)
    text, numeric = versions(player_zip.name, version)
    compiler = find_makensis(makensis)
    out_dir.mkdir(parents=True, exist_ok=True)
    target = (out_dir / name).resolve()
    target.unlink(missing_ok=True)
    with tempfile.TemporaryDirectory(prefix="eawr-setup-") as scratch:
        payload = Path(scratch) / "payload"
        payload.mkdir()
        files = extract(player_zip, payload)
        include = Path(scratch) / "files.nsh"
        include.write_text(files_include(files, uninstaller_command), encoding="utf-8-sig", newline="\n")
        size_kb = (sum((payload / rel).stat().st_size for rel in files) + 1023) // 1024
        defines = {"VERSION": text, "VIVERSION": numeric, "PAYLOAD": str(payload / "*"), "FILES_NSH": str(include),
                   "OUTFILE": str(target), "SIZE_KB": str(size_kb), "ICON": str(ICON)}
        command = [compiler, "-V2", "-WX", "-INPUTCHARSET", "UTF8",
                   *(f"-D{key}={value}" for key, value in defines.items()), str(SCRIPT)]
        try:
            done = subprocess.run(command, env=env, capture_output=True, text=True, errors="replace", timeout=1800)
        except OSError as error:
            raise InstallerError(f"cannot run {compiler}: {error}") from error
        if done.returncode != 0 or not target.is_file():
            target.unlink(missing_ok=True)
            raise InstallerError(f"makensis failed (exit {done.returncode}): {(done.stdout + done.stderr)[-2000:]}")
    return target


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("player_zip", type=Path, help="the release's Windows player zip")
    parser.add_argument("--out", type=Path, required=True, help="folder for the setup .exe")
    parser.add_argument("--makensis", default="", help="the NSIS compiler (default: makensis on PATH)")
    parser.add_argument("--version", default="", help="version text, when it is not the one in the zip name")
    args = parser.parse_args(argv)
    try:
        target = build(args.player_zip, args.out, args.makensis, version=args.version)
    except (InstallerError, OSError, zipfile.BadZipFile, subprocess.SubprocessError) as error:
        print(f"build_installer: {error}", file=sys.stderr)
        return 2
    print(f"{target} ({target.stat().st_size} bytes, unsigned)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
