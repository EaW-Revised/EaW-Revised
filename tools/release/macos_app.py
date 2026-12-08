#!/usr/bin/env python3
"""The macOS (Apple Silicon) player as one unsigned app bundle, with Revised Launcher (the mod manager) as on Windows.

    python tools/release/macos_app.py --godot <godot.macos.editor.universal> --eawr <eawr>
        --mods-service <eawr_mods_service> --version <version> --out <folder>
        [--launcher-artifact <eawr-launcher-<version>.zip>] [--revised-layer <dir> | --allow-missing-revised-layer]
        [--expect-identity <commit>]

Writes eaw-revised-<version>-macos-arm64.zip: one folder holding "EAW Revised.app" and the player README. The bundle's
Contents/MacOS holds the player layout the native launcher expects beside itself (godot/, project/, launcher/, the mods
service), because eawr finds every sibling through its own path. Opening the app starts Revised Launcher; `--play`
starts the game directly.

The app is deliberately not signed with a Developer ID or notarised: every Mach-O keeps only the ad-hoc signature its
linker gave it, and players approve the app once (readme-macos-player.md). Nothing is written inside the bundle when it
runs, so the pre-imported project works from a read-only copy. Runs on macOS only (sips, iconutil and ditto).
"""
from __future__ import annotations

import argparse
import json
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from dataclasses import dataclass, replace
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "apps/viewer/tools"))
sys.path.insert(0, str(ROOT / "tools/common"))
sys.path.insert(0, str(ROOT / "tools/release"))
# Not package_release.py: it imports maintainer-only tooling that the public tree does not carry, so the few player-folder
# rules this file shares with it are restated here, as linux_appimage.py does.
import export_package  # noqa: E402  (the pinned engine identity, the licence bundle)
import launcher_artifact  # noqa: E402
from eawr_python_helpers import sha256_file  # noqa: E402

PLATFORM = "macos-arm64"
APP_NAME = "EAW Revised"
BUNDLE_IDENTIFIER = "io.github.eaw-revised.eawr"
# The launcher and the viewer extension are built for this release (docs/build.md, macOS section).
MINIMUM_MACOS_VERSION = "14.0"
ARCHITECTURE = "arm64"
ENTRY_SCRIPT = ROOT / "tools/release/macos/start.sh"
PLAYER_README = ROOT / "tools/release/readme-macos-player.md"
ICON_SOURCE = ROOT / "tools/revised_icon/revised-logo-1024.png"
ICON_NAME = "eawr"
# The point sizes an .icns carries, each also at twice the pixels for Retina displays.
ICON_POINT_SIZES = (16, 32, 128, 256, 512)
ENGINE_PIN_LABEL = "eawr-5b733a90f-macos-universal"
# The launcher looks for this exact name under godot/ (apps/launcher/src/launcher_flow.hpp, kGodotExecutableName).
ENGINE = "godot/godot.macos.editor.universal"
VIEWER_PROJECT = ROOT / "apps/viewer/project"
EXTENSION = VIEWER_PROJECT / "bin" / "libeawr_viewer.macos.template_release.arm64.dylib"
NATIVE_PROGRAMS = ("eawr", "eawr_mods_service", "eawr_loadcheck")
EXECUTABLE_MODE = 0o755
PLAYER_SUMS = "SHA256SUMS"
IMPORT_TIMEOUT_SECONDS = 180
# How much of a failed import's output its error message quotes.
IMPORT_OUTPUT_TAIL_CHARS = 400
# What a pre-imported project must hold so starting it never writes beside the project (as package_release.py).
PREIMPORT_FILES = (".godot/extension_list.cfg", ".godot/global_script_class_cache.cfg", ".godot/uid_cache.bin")
# Nothing the game owns may ride along in a player (as package_release.py).
FORBIDDEN_PLAYER_SUFFIXES = export_package.FORBIDDEN_PCK_SUFFIXES | {".ttf", ".otf", ".meg", ".tga"}
GAME_EXECUTABLE_NAME = "starwarsg.exe"
# A player's Mac has only these: the root test build's Homebrew libc++ (docs/build.md) is not there.
SYSTEM_LIBRARY_PREFIXES = ("/usr/lib/", "/System/Library/")
# The Revised layer ships exactly these reviewed files and bytes, as a public Windows kit does (package_release.py).
REVISED_LAYER_MANIFEST = ROOT / "tools/release/revised-layer-manifest.json"
REVISED_LAYER_MANIFEST_SCHEMA = 1
# How many differing layer files an error names.
LAYER_DIFFERENCES_SHOWN = 5
# The identity the CMake build-identity module embeds: <version>+<40-hex commit>[+dirty]+gcsync<N> (as package_release.py).
BUILD_IDENTITY_PATTERN = re.compile(rb"[0-9][A-Za-z0-9_.-]*\+([0-9a-f]{40})((?:\+[A-Za-z0-9_.-]+)*)")


@dataclass(frozen=True)
class KitInputs:
    godot: Path
    eawr: Path
    mods_service: Path
    launcher_artifact: Path | None
    launcher_pin: Path
    revised_layer: Path | None
    allow_missing_revised_layer: bool
    expect_identity: str


def pinned_engine_sha256() -> str:
    pins: dict[str, Any] = json.loads((ROOT / "tools/engine_pins.json").read_text(encoding="utf-8"))
    try:
        return pins["engines"][ENGINE_PIN_LABEL]["files"][Path(ENGINE).name]
    except KeyError as error:
        raise ValueError(f"tools/engine_pins.json has no {Path(ENGINE).name} under {ENGINE_PIN_LABEL}") from error


def loadcheck_beside(mods_service: Path) -> Path:
    return mods_service.parent / "eawr_loadcheck"


def version_numbers(version: str) -> tuple[int, ...]:
    return tuple(int(part) for part in version.split("."))


def git_head() -> str:
    return subprocess.run(["git", "-C", str(ROOT), "rev-parse", "HEAD"], capture_output=True, text=True,
                          check=True).stdout.strip()


def embedded_identities(binary: Path) -> set[tuple[str, bool]]:
    """Every (commit, is_dirty) build identity embedded in a binary."""
    matches = BUILD_IDENTITY_PATTERN.finditer(binary.read_bytes())
    return {(match[1].decode(), b"+dirty" in match[2]) for match in matches}


def require_build_identity(binary: Path, commit: str, is_required: bool) -> None:
    """Refuse a binary built from another commit or an uncommitted tree; an optional one only has to match if it says."""
    identities = embedded_identities(binary)
    if is_required and not identities:
        raise ValueError(f"{binary.name} embeds no build identity (expected commit {commit})")
    for found_commit, is_dirty in sorted(identities):
        if found_commit != commit or is_dirty:
            raise ValueError(f"{binary.name} was built from {found_commit}{'+dirty' if is_dirty else ''}, not the packaged "
                             f"commit {commit}: rebuild it")


def layer_files(folder: Path) -> dict[str, tuple[int, str]]:
    """Each file of a Revised layer folder as (size, sha256), keyed by its path inside the layer."""
    return {path.relative_to(folder).as_posix(): (path.stat().st_size, sha256_file(path))
            for path in folder.rglob("*") if path.is_file()}


def require_reviewed_revised_layer(folder: Path) -> None:
    """Refuse a layer that is not exactly the reviewed files: an extra .wav could be the game's own audio."""
    if any(path.is_symlink() for path in folder.rglob("*")):
        raise ValueError(f"the Revised layer must not contain symlinks: {folder}")
    manifest: dict[str, Any] = json.loads(REVISED_LAYER_MANIFEST.read_text(encoding="utf-8"))
    if manifest.get("schema") != REVISED_LAYER_MANIFEST_SCHEMA:
        raise ValueError(f"{REVISED_LAYER_MANIFEST.name} is not schema {REVISED_LAYER_MANIFEST_SCHEMA}")
    reviewed = {name: (entry["size"], entry["sha256"]) for name, entry in manifest["files"].items()}
    found = layer_files(folder)
    differing = sorted(name for name in found.keys() | reviewed.keys() if found.get(name) != reviewed.get(name))
    if differing:
        raise ValueError(f"the Revised layer at {folder} differs from {REVISED_LAYER_MANIFEST.name} in {len(differing)} "
                         f"files, such as {differing[:LAYER_DIFFERENCES_SHOWN]}")


def require_portable_binary(binary: Path) -> None:
    """Refuse a binary not built for Apple Silicon, that loads a library outside the system, or that needs a newer macOS
    than the app's floor."""
    architectures = subprocess.run(["lipo", "-archs", str(binary)], capture_output=True, text=True, check=True).stdout
    if ARCHITECTURE not in architectures.split():
        raise ValueError(f"{binary.name} is built for {architectures.strip()}, not {ARCHITECTURE}")
    libraries = subprocess.run(["otool", "-L", str(binary)], capture_output=True, text=True, check=True).stdout
    own_id = f"@rpath/{binary.name}"  # a dylib lists its own install name first
    linked = [line.split(" (compatibility")[0].strip() for line in libraries.splitlines()[1:]]
    foreign = [library for library in linked if library != own_id and not library.startswith(SYSTEM_LIBRARY_PREFIXES)]
    if foreign:
        raise ValueError(f"{binary.name} loads {foreign}, which a player's Mac does not have: build it with Apple clang "
                         "(docs/build.md, macOS player app)")
    load_commands = subprocess.run(["otool", "-l", str(binary)], capture_output=True, text=True, check=True).stdout
    floors = re.findall(r"^\s*minos (\S+)$", load_commands, re.MULTILINE)
    if not floors or any(version_numbers(floor) > version_numbers(MINIMUM_MACOS_VERSION) for floor in floors):
        raise ValueError(f"{binary.name} needs macOS {floors or 'unknown'}, not {MINIMUM_MACOS_VERSION}: build it with "
                         f"-DCMAKE_OSX_DEPLOYMENT_TARGET={MINIMUM_MACOS_VERSION}")


def require_inputs(inputs: KitInputs) -> None:
    """Refuse a missing, unportable or stale binary, an engine other than the pinned patched macOS build, or an unreviewed
    Revised layer, before any slow step."""
    loadcheck = loadcheck_beside(inputs.mods_service)
    built = (inputs.eawr, inputs.mods_service, loadcheck, EXTENSION)
    for path in (inputs.godot, *built):
        if not path.is_file():
            raise FileNotFoundError(f"missing: {path}")
    for path in built:
        require_portable_binary(path)
    expected = pinned_engine_sha256()
    observed = sha256_file(inputs.godot)
    if observed != expected:
        raise ValueError(f"{inputs.godot.name} sha256 {observed} is not the pinned patched macOS engine {expected}")
    # The native launcher embeds no build identity; the load check is optional as in package_release.py.
    for binary, is_required in ((EXTENSION, True), (inputs.mods_service, True), (loadcheck, False), (inputs.eawr, False)):
        require_build_identity(binary, inputs.expect_identity, is_required)
    if inputs.revised_layer is not None:
        require_reviewed_revised_layer(inputs.revised_layer)
    elif not inputs.allow_missing_revised_layer:
        raise FileNotFoundError("no --revised-layer: pass it, or --allow-missing-revised-layer for a test kit")


def copy_viewer_project(project: Path, extension: Path, target: Path) -> None:
    """The viewer project's committed files plus this platform's extension: a dev checkout's ignored and untracked files
    (replays, scene dumps, perf runs) stay behind."""
    listing = subprocess.run(["git", "-C", str(project), "ls-files", "-z", "--", "."], capture_output=True, text=True,
                             check=True).stdout
    relatives = [Path(name) for name in listing.split("\0") if name]
    for relative in (*relatives, extension.relative_to(project)):
        (target / relative).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(project / relative, target / relative)


def preimport_project(engine: Path, project: Path) -> None:
    """Let the shipped engine write the project's .godot metadata once, so a read-only app starts without writing.

    The exit code proves nothing (the viewer's host node may end the run itself), so the files are checked instead.
    """
    result = subprocess.run([str(engine), "--headless", "--path", str(project), "--import"], capture_output=True,
                            text=True, timeout=IMPORT_TIMEOUT_SECONDS, check=False)
    shutil.rmtree(project / ".godot" / "editor", ignore_errors=True)
    for leftover in (project / "bin").glob("~*"):  # the patched Godot's import copies the extension there
        leftover.unlink()
    missing = [name for name in PREIMPORT_FILES if not (project / name).is_file()]
    if missing:
        output_tail = (result.stdout + result.stderr)[-IMPORT_OUTPUT_TAIL_CHARS:]
        raise RuntimeError(f"the pre-import did not write {', '.join(missing)} (exit {result.returncode}: {output_tail})")


def stage_revised_layer(player: Path, source: Path | None) -> None:
    """Copy the Revised layer to Revised/ beside the game; a test kit may go without it (require_inputs decided)."""
    if source is None:
        print("macos_app: warning: no Revised layer; Revised Launcher shows its row as missing", file=sys.stderr)
        return
    shutil.copytree(source, player / "Revised")
    require_reviewed_revised_layer(player / "Revised")  # the copy, not only the source require_inputs checked


def install_manager(inputs: KitInputs, player: Path, scratch: Path) -> tuple[dict[str, Any], frozenset[str]]:
    """The pinned Revised Launcher project as launcher/; returns its pin and the player paths of its own files."""
    pin = launcher_artifact.read_pin(inputs.launcher_pin)
    manager_zip = launcher_artifact.obtain(inputs.launcher_artifact, pin, scratch)
    launcher_artifact.install(player / "launcher", manager_zip, inputs.launcher_pin)
    (player / "launcher-pin.json").write_text(json.dumps(pin, indent=2) + "\n", encoding="utf-8", newline="\n")
    with zipfile.ZipFile(manager_zip) as archive:
        manager_files = frozenset(f"launcher/{name}" for name in archive.namelist() if not name.endswith("/"))
    return pin, manager_files


def write_runtime(player: Path) -> None:
    """runtime.json: the hashes the launcher checks the engine against, as in the Windows and Linux players."""
    runtime: dict[str, str] = {
        "schema": "eawr-player-runtime/1",
        "variant": "player",
        "platform": PLATFORM,
        "godot_identity": export_package.PINNED_GODOT_IDENTITY,
        "godot_sha256": sha256_file(player / ENGINE),
        "launcher_sha256": sha256_file(player / "eawr"),
        "mods_service_sha256": sha256_file(player / "eawr_mods_service"),
        "extension_sha256": sha256_file(EXTENSION),
    }
    (player / "runtime.json").write_text(json.dumps(runtime, indent=2) + "\n", encoding="utf-8", newline="\n")


def reject_game_files(player: Path, manager_files: frozenset[str]) -> None:
    """Nothing the game owns may ride along; the pinned manager's own images are exempt, as in the Windows kit."""
    forbidden: list[str] = []
    for path in player.rglob("*"):
        relative = path.relative_to(player).as_posix()
        is_game_suffix = path.suffix.lower() in FORBIDDEN_PLAYER_SUFFIXES and relative not in manager_files
        is_leftover = path.name.startswith("~") or path.suffix.lower() == ".pdb"
        is_game_executable = path.name.casefold() == GAME_EXECUTABLE_NAME
        if path.is_file() and (is_game_suffix or is_leftover or is_game_executable):
            forbidden.append(relative)
    if forbidden:
        raise ValueError(f"the player would carry game files or build leftovers: {sorted(forbidden)}")


def write_player_sums(player: Path) -> None:
    files = sorted(path for path in player.rglob("*") if path.is_file())
    sums = "".join(f"{sha256_file(path)}  {path.relative_to(player).as_posix()}\n" for path in files)
    (player / PLAYER_SUMS).write_text(sums, encoding="utf-8", newline="\n")


def stage_player(inputs: KitInputs, player: Path, scratch: Path) -> dict[str, Any]:
    """Fill Contents/MacOS with the player layout and the bundle's entry script; returns the manager pin installed."""
    copy_viewer_project(VIEWER_PROJECT, EXTENSION, player / "project")
    (player / ENGINE).parent.mkdir(parents=True)
    shutil.copyfile(inputs.godot, player / ENGINE)
    sources = (inputs.eawr, inputs.mods_service, loadcheck_beside(inputs.mods_service))
    for source, name in zip(sources, NATIVE_PROGRAMS, strict=True):
        shutil.copyfile(source, player / name)
    shutil.copyfile(ENTRY_SCRIPT, player / APP_NAME)
    for name in (*NATIVE_PROGRAMS, ENGINE, APP_NAME):
        (player / name).chmod(EXECUTABLE_MODE)  # copyfile drops the mode; the pre-import below runs the engine
    preimport_project(player / ENGINE, player / "project")
    pin, manager_files = install_manager(inputs, player, scratch)
    stage_revised_layer(player, inputs.revised_layer)
    for name in ("LICENSE", "THIRD_PARTY_NOTICES.md"):
        shutil.copyfile(ROOT / name, player / name)
    export_package.bundle_licenses(player)
    write_runtime(player)
    reject_game_files(player, manager_files)
    write_player_sums(player)
    return pin


def bundle_version(version: str) -> str:
    """CFBundleShortVersionString takes up to three dot-separated integers: v0.3.13-preview.1 becomes 0.3.13."""
    match = re.match(r"v?(\d+(?:\.\d+){0,2})", version)
    if match is None:
        raise ValueError(f"the version must start with a number such as 0.3.13: {version!r}")
    return match.group(1)


def write_info_plist(contents: Path, version: str) -> None:
    info: dict[str, object] = {
        "CFBundleName": APP_NAME,
        "CFBundleDisplayName": APP_NAME,
        "CFBundleIdentifier": BUNDLE_IDENTIFIER,
        "CFBundleExecutable": APP_NAME,
        "CFBundleIconFile": ICON_NAME,
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": bundle_version(version),
        "CFBundleVersion": bundle_version(version),
        "LSMinimumSystemVersion": MINIMUM_MACOS_VERSION,
        # The bundle's executable is a shell script, which names no architecture; without this macOS may ask for Rosetta.
        "LSArchitecturePriority": [ARCHITECTURE],
        "NSHighResolutionCapable": True,
    }
    with (contents / "Info.plist").open("wb") as stream:
        plistlib.dump(info, stream)


def write_icon(resources: Path, scratch: Path) -> None:
    """The Revised logo as an .icns: sips scales the 1024 px source into an iconset, iconutil packs it."""
    iconset = scratch / f"{ICON_NAME}.iconset"
    iconset.mkdir()
    for points in ICON_POINT_SIZES:
        for scale, suffix in ((1, ""), (2, "@2x")):
            pixels = str(points * scale)
            target = iconset / f"icon_{points}x{points}{suffix}.png"
            subprocess.run(["sips", "-z", pixels, pixels, str(ICON_SOURCE), "--out", str(target)], check=True,
                           stdout=subprocess.DEVNULL)
    subprocess.run(["iconutil", "-c", "icns", str(iconset), "-o", str(resources / f"{ICON_NAME}.icns")], check=True)


def build_app(inputs: KitInputs, version: str, app: Path, scratch: Path) -> dict[str, Any]:
    contents = app / "Contents"
    player = contents / "MacOS"
    resources = contents / "Resources"
    player.mkdir(parents=True)
    resources.mkdir()
    pin = stage_player(inputs, player, scratch)
    write_info_plist(contents, version)
    write_icon(resources, scratch)
    return pin


def pack(folder: Path, target: Path) -> None:
    """ditto writes the zip Finder's Archive Utility expects: modes kept, no resource-fork side files."""
    target.unlink(missing_ok=True)
    subprocess.run(["ditto", "-c", "-k", "--norsrc", "--keepParent", str(folder), str(target)], check=True)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--godot", type=Path, required=True, help="the pinned patched engine (godot.macos.editor.universal)")
    parser.add_argument("--eawr", type=Path, required=True, help="the native launcher (apps/launcher: eawr)")
    parser.add_argument("--mods-service", type=Path, required=True, help="eawr_mods_service; eawr_loadcheck must be beside it")
    parser.add_argument("--launcher-artifact", type=Path, help="local pinned manager zip; otherwise its GitHub release")
    parser.add_argument("--launcher-pin", type=Path, default=launcher_artifact.DEFAULT_PIN)
    parser.add_argument("--revised-layer", type=Path, help="the Revised layer source (Data/Audio and Data/XML)")
    parser.add_argument("--allow-missing-revised-layer", action="store_true", help="pack without the layer (test kits only)")
    parser.add_argument("--expect-identity", help="the commit the binaries must be built from (default: git HEAD)")
    parser.add_argument("--version", required=True, help="the release version, for example v0.3.13")
    parser.add_argument("--out", type=Path, required=True)
    arguments = parser.parse_args(argv)
    if sys.platform != "darwin":
        parser.error("the macOS app is packed on macOS (sips, iconutil and ditto)")
    stem = f"eaw-revised-{arguments.version}-{PLATFORM}"
    target = arguments.out / f"{stem}.zip"
    try:
        inputs = KitInputs(arguments.godot, arguments.eawr, arguments.mods_service, arguments.launcher_artifact,
                           arguments.launcher_pin, arguments.revised_layer, arguments.allow_missing_revised_layer,
                           (arguments.expect_identity or git_head()).strip().lower())
        require_inputs(inputs)
        arguments.out.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="eawr-macos-app-") as temporary:
            scratch = Path(temporary)
            # Fetch and verify the pinned manager now, so a bad pin or failed download stops before the slow pre-import;
            # install_manager then re-verifies this local zip without downloading again.
            manager_pin = launcher_artifact.read_pin(inputs.launcher_pin)
            inputs = replace(inputs, launcher_artifact=launcher_artifact.obtain(inputs.launcher_artifact, manager_pin, scratch))
            folder = scratch / stem
            pin = build_app(inputs, arguments.version, folder / f"{APP_NAME}.app", scratch)
            shutil.copyfile(PLAYER_README, folder / "README.md")
            pack(folder, target)
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError, zipfile.BadZipFile) as error:
        print(f"macos_app: {error}", file=sys.stderr)
        return 2
    print(f"macos_app: {target} ({sha256_file(target)}), manager {pin['launcher_version']}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
