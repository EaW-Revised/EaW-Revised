#!/usr/bin/env python3
"""The Linux x64 player as one AppImage, with Revised Launcher (the mod manager) as on Windows.

    python tools/release/linux_appimage.py --player <Linux x64 player zip or folder> --eawr <eawr>
        --mods-service <eawr_mods_service> [--launcher-artifact <eawr-launcher-<version>.zip>] [--launcher-pin <pin>]
        --appimagetool <appimagetool-x86_64.AppImage> --out <folder>

The player (tools/release/package_release.py --platform linux-x64: the pinned patched engine, the pre-imported game
project, runtime.json) gets the native launcher `eawr` (apps/launcher, the Linux build of EAWR.exe), the pinned manager
project as launcher/ (config/launcher-pin.json, as the Windows kit) and the Linux mods service with its load-check helper
(eawr_loadcheck, found beside the service). AppRun opens Revised Launcher; `--play` starts the game directly.

Nothing is written inside the image when it runs: the launcher, the manager and the game keep their files in the
player's data folder (~/.local/share/godot/app_userdata). The image holds no game data: the launcher finds the
player's own Forces of Corruption (Steam, including Flatpak and Snap Steam, or a folder the player picks).

--launcher-project <folder> takes a manager project folder instead of the pinned artifact: an unpinned test image.
appimagetool runs with APPIMAGE_EXTRACT_AND_RUN=1, so packaging needs no FUSE.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/common"))
sys.path.insert(0, str(ROOT / "tools/release"))
import hidden_console  # noqa: E402
import launcher_artifact  # noqa: E402

hidden_console.install()

TEMPLATE = ROOT / "tools/release/appimage"
ICON = ROOT / "tools/revised_icon/revised-logo-256.png"
ENGINE = "godot/godot.linuxbsd.editor.x86_64"
EXECUTABLE_MODE = 0o755
PLAYER_SUMS = "SHA256SUMS"
NATIVE = ("eawr", "eawr_mods_service", "eawr_loadcheck")


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def player_folder(source: Path, scratch: Path) -> Path:
    """The player folder: `source` itself, or the one top folder of the player zip."""
    if source.is_dir():
        return source
    with zipfile.ZipFile(source) as archive:
        for entry in archive.infolist():
            name = entry.filename
            if name.startswith("/") or ".." in Path(name).parts or "\\" in name:
                raise ValueError(f"unsafe player archive entry: {name}")
        archive.extractall(scratch / "player")
    tops = [path for path in (scratch / "player").iterdir() if path.is_dir()]
    if len(tops) != 1:
        raise ValueError(f"the player zip must hold one folder: {source}")
    return tops[0]


def stage(player: Path, eawr: Path, service: Path, launcher_artifact_zip: Path | None, launcher_project: Path | None,
          pin: Path, appdir: Path, allow_missing_revised_layer: bool = False) -> dict:
    for required in (ENGINE, "project/project.godot", "runtime.json"):
        if not (player / required).exists():
            raise FileNotFoundError(f"not a Linux x64 player folder (no {required}): {player}")
    # Revised Launcher lists the built-in Revised layer from Revised/Data beside the game; a player without it shows that
    # row as missing. package_release.py adds it (--revised-layer or EAWR_REVISED_LAYER_DIR).
    if not (player / "Revised" / "Data").is_dir() and not allow_missing_revised_layer:
        raise FileNotFoundError(f"the player has no Revised layer (Revised/Data): {player}; package it with --revised-layer, "
                                "or pass --allow-missing-revised-layer for a test image")
    helper = service.parent / "eawr_loadcheck"
    for path in (eawr, service, helper):
        if not path.is_file():
            raise FileNotFoundError(f"missing: {path}")
    shutil.copytree(player, appdir, symlinks=False)
    for leftover in ("play.sh", PLAYER_SUMS):
        (appdir / leftover).unlink(missing_ok=True)  # the AppImage starts through AppRun; its sums are rewritten below
    if launcher_project is not None:
        if not (launcher_project / "project.godot").is_file():
            raise FileNotFoundError(f"no project.godot in {launcher_project}")
        shutil.copytree(launcher_project, appdir / "launcher", ignore=shutil.ignore_patterns("tests", ".godot"))
        # A release zip carries the script class cache Godot needs to resolve class_name types read-only; a project
        # folder gets it from one import with the image's engine (the editor files that import also writes are dropped).
        engine = appdir / ENGINE
        engine.chmod(EXECUTABLE_MODE)
        subprocess.run([str(engine), "--headless", "--path", str(appdir / "launcher"), "--import"], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=300)
        shutil.rmtree(appdir / "launcher" / ".godot" / "editor", ignore_errors=True)
        if not (appdir / "launcher" / ".godot" / "global_script_class_cache.cfg").is_file():
            raise RuntimeError("the manager import wrote no script class cache")
        manager = {"launcher_version": "unpinned", "source": str(launcher_project)}
    else:
        manager = launcher_artifact.install(appdir / "launcher", launcher_artifact_zip, pin)
    for source, name in ((eawr, "eawr"), (service, "eawr_mods_service"), (helper, "eawr_loadcheck")):
        shutil.copyfile(source, appdir / name)
    for name in (*NATIVE, ENGINE):
        (appdir / name).chmod(EXECUTABLE_MODE)
    runtime = json.loads((appdir / "runtime.json").read_text(encoding="utf-8"))
    runtime["launcher_sha256"] = sha256_file(appdir / "eawr")
    runtime["mods_service_sha256"] = sha256_file(appdir / "eawr_mods_service")
    (appdir / "runtime.json").write_text(json.dumps(runtime, indent=2) + "\n", encoding="utf-8", newline="\n")
    (appdir / "launcher-pin.json").write_text(json.dumps(manager, indent=2) + "\n", encoding="utf-8", newline="\n")
    shutil.copyfile(TEMPLATE / "AppRun", appdir / "AppRun")
    (appdir / "AppRun").chmod(EXECUTABLE_MODE)
    shutil.copyfile(TEMPLATE / "eawr.desktop", appdir / "eawr.desktop")
    shutil.copyfile(ICON, appdir / "eawr.png")
    os.symlink("eawr.png", appdir / ".DirIcon")
    files = sorted(path for path in appdir.rglob("*") if path.is_file() and not path.is_symlink())
    sums = "".join(f"{sha256_file(path)}  {path.relative_to(appdir).as_posix()}\n" for path in files)
    (appdir / PLAYER_SUMS).write_text(sums, encoding="utf-8", newline="\n")
    return manager


def pack(appimagetool: Path, appdir: Path, target: Path) -> None:
    environment = dict(os.environ, ARCH="x86_64", APPIMAGE_EXTRACT_AND_RUN="1")
    subprocess.run([str(appimagetool), "--no-appstream", str(appdir), str(target)], check=True, env=environment,
                   stdout=subprocess.DEVNULL)
    target.chmod(EXECUTABLE_MODE)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--player", type=Path, required=True, help="the Linux x64 player zip or folder (package_release.py)")
    parser.add_argument("--eawr", type=Path, required=True, help="the Linux launcher (apps/launcher: eawr)")
    parser.add_argument("--mods-service", type=Path, required=True, help="eawr_mods_service; eawr_loadcheck must be beside it")
    manager = parser.add_mutually_exclusive_group()
    manager.add_argument("--launcher-artifact", type=Path, help="local pinned manager zip; otherwise its GitHub release")
    manager.add_argument("--launcher-project", type=Path, help="an unpinned manager project folder (test images only)")
    parser.add_argument("--launcher-pin", type=Path, default=launcher_artifact.DEFAULT_PIN)
    parser.add_argument("--allow-missing-revised-layer", action="store_true",
                        help="pack a player without the Revised layer (test images only)")
    parser.add_argument("--appimagetool", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    arguments = parser.parse_args()
    arguments.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="eawr-appimage-", dir=arguments.out) as temporary:
        scratch = Path(temporary)
        player = player_folder(arguments.player, scratch)
        appdir = scratch / "EAWR.AppDir"
        manager = stage(player, arguments.eawr, arguments.mods_service, arguments.launcher_artifact,
                        arguments.launcher_project, arguments.launcher_pin, appdir, arguments.allow_missing_revised_layer)
        name = player.name + ".AppImage"  # eaw-revised-<version>-linux-x64-player.AppImage (owner 12-07)
        target = arguments.out / name
        pack(arguments.appimagetool, appdir, target)
    print(f"linux_appimage: {target} ({sha256_file(target)}), manager {manager.get('launcher_version')}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
