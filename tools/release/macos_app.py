"""The rules of the Mac app that package_release.py packs (EAWR.app, docs/releasing.md "The Mac app").

What a player's Mac must be able to load, what Info.plist says, how the app starts and which project files it carries. They
are apart from package_release.py so that the public repository can test them on its Mac runner: that packager also names
maintainer tooling the public tree does not have, so the public export leaves its tests out.

The checks, the entry through a link, the committed-files rule and most test cases follow the earlier macOS packager that
molosat wrote for the public repository, adapted to this app's layout.
"""
from __future__ import annotations

import os
import re
import subprocess
from collections.abc import Iterable
from pathlib import Path

ARCHITECTURE = "arm64"
# LSMinimumSystemVersion of the app, and the deployment target its programs are built with.
MINIMUM_VERSION = "14.0"
# A player's Mac has only these libraries: a Homebrew libc++, as the root test build links (docs/build.md), is not there.
SYSTEM_LIBRARY_PREFIXES = ("/usr/lib/", "/System/Library/")
GAME_EXECUTABLE = "starwarsg.exe"
# What the viewer's build copies into the project's ignored common/ (apps/viewer/CMakeLists.txt) and the viewer reads there.
BUILT_PROJECT_FILES = ("common/original-v1.eawr-replay", "common/scene.json")
NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)  # on Windows only

# Contents/MacOS/start, the entry of an app with Revised Launcher. As the AppImage: it opens the manager, and --play as the
# first argument starts the game directly. The path is resolved, so a link to it from elsewhere (~/bin) finds the app.
START_SCRIPT = """#!/bin/sh
here=$(dirname "$(readlink -f "$0")")
if [ "${1:-}" = --play ]; then shift; exec "$here/EAWR" "$@"; fi
exec "$here/EAWR" --mods "$@"
"""


def _tool(*command: str) -> str:
    result = subprocess.run(list(command), capture_output=True, text=True, check=False, creationflags=NO_WINDOW)
    if result.returncode != 0:
        raise ValueError(f"{command[0]} failed on {Path(command[-1]).name}: {result.stderr.strip()}")
    return result.stdout


def _numbers(version: str) -> tuple[int, ...]:
    return tuple(int(part) for part in version.split("."))


def require_portable_binaries(binaries: Iterable[Path]) -> None:
    """Refuse a program or library that a player's Mac cannot load: not built for Apple Silicon, loading a library from
    outside the system, or needing a newer macOS than the app says."""
    for binary in binaries:
        architectures = _tool("lipo", "-archs", str(binary)).split()
        if ARCHITECTURE not in architectures:
            raise ValueError(f"{binary.name} is built for {' '.join(architectures) or 'nothing'}, not {ARCHITECTURE}")
        # The first line names the file; a library then lists its own install name among what it loads.
        linked = [line.split(" (compatibility")[0].strip() for line in _tool("otool", "-L", str(binary)).splitlines()[1:]
                  if line.startswith(("\t", " "))]
        foreign = [name for name in linked if not name.startswith(SYSTEM_LIBRARY_PREFIXES)
                   and name not in (f"@rpath/{binary.name}", f"@loader_path/{binary.name}")]
        if foreign:
            raise ValueError(f"{binary.name} loads {', '.join(foreign)}, which a player's Mac does not have: build it with "
                             "Apple's compiler (/usr/bin/clang), not Homebrew's")
        floors = re.findall(r"^\s*minos (\S+)$", _tool("otool", "-l", str(binary)), re.MULTILINE)
        if not floors or any(_numbers(floor) > _numbers(MINIMUM_VERSION) for floor in floors):
            raise ValueError(f"{binary.name} needs macOS {', '.join(floors) or 'unknown'}, newer than {MINIMUM_VERSION}: "
                             f"build it with -DCMAKE_OSX_DEPLOYMENT_TARGET={MINIMUM_VERSION}")


def bundle_version(version: str) -> str:
    """The version Info.plist may carry: at most three numbers, so v0.3.16-preview.1 is 0.3.16."""
    match = re.match(r"v?(\d+(?:\.\d+){0,2})", version)
    if match is None:
        raise ValueError(f"invalid macOS app version {version!r}: it must start with a number, such as v0.3.16")
    return match[1]


def info_plist(version: str, executable: str) -> dict[str, object]:
    """Info.plist of the app; executable is the program in Contents/MacOS that opening the app starts."""
    number = bundle_version(version)
    return {"CFBundleExecutable": executable, "CFBundleIdentifier": "org.eawrevised.preview", "CFBundleName": "EAWR",
            "CFBundlePackageType": "APPL", "CFBundleShortVersionString": number, "CFBundleVersion": number,
            "LSMinimumSystemVersion": MINIMUM_VERSION,
            # The entry may be a shell script, which names no architecture: without this macOS can ask for Rosetta.
            "LSArchitecturePriority": [ARCHITECTURE]}


def project_files(project: Path, extension: Path) -> list[Path]:
    """The viewer project's committed files, the two the build adds and this platform's extension, relative to the project.

    What a developer's checkout holds beside them (replays, scene dumps, other platforms' libraries) stays behind."""
    listing = subprocess.run(["git", "-C", str(project), "ls-files", "-z"], capture_output=True, check=False,
                             creationflags=NO_WINDOW)
    if listing.returncode != 0:
        raise ValueError(f"the Mac app is packed from a git checkout: {os.fsdecode(listing.stderr).strip()}")
    committed = {Path(os.fsdecode(name)) for name in listing.stdout.split(b"\0") if name}
    if not committed:
        raise ValueError(f"git lists no committed files in {project}")
    built = {Path(name) for name in BUILT_PROJECT_FILES}
    missing = sorted(path.as_posix() for path in built if not (project / path).is_file())
    if missing:
        raise FileNotFoundError(f"the viewer's build did not write {', '.join(missing)} into {project}")
    return sorted(committed | built | {extension.relative_to(project)})


def reject_game_files(app: Path, suffixes: Iterable[str], own_images: Iterable[Path] = ()) -> None:
    """Nothing the game owns may ride along; own_images are the project's own art with one of these suffixes."""
    refused, allowed = frozenset(suffixes), frozenset(own_images)
    for path in sorted(app.rglob("*")):
        if path.is_file() and path not in allowed and (path.suffix.lower() in refused or path.name.casefold() == GAME_EXECUTABLE):
            raise ValueError(f"macOS app contains forbidden payload: {path.relative_to(app).as_posix()}")
