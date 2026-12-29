#!/usr/bin/env python3
"""Check that all files of one release carry the same build identity, on every platform.

    python tools/release/check_release_builds.py <release folder> [--tag v0.3.16-preview.2]

The lobby admits a player only with the host's exact build identity (<version>+<commit>+gcsync<N>, net::validate_online_build).
A Linux package built from another commit than the Windows one therefore cannot play with it, even with the same version
number. This reads the identity out of the binaries in every release zip and Linux AppImage of the folder and compares
them with each other and with the build_id of the update manifests. Every file of every platform, the Mac app included, must
also report the release's own version (the tag without its v, or the version of update-manifest.json): a preview whose programs
call themselves plain 0.3.16 is refused, because its launcher shows that and never finds the next preview. Nothing of the game
is executed. Reading an AppImage needs
unsquashfs (squashfs-tools); on Linux without it the AppImage's own `--appimage-extract` unpacks a copy of it.
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/common"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import hidden_console  # noqa: E402

hidden_console.install()
import release_version  # noqa: E402
import update_manifest  # noqa: E402

# The build-identity text the CMake build puts into the binaries.
IDENTITY = re.compile(rb"[0-9][A-Za-z0-9_.-]*\+[0-9a-f]{40}(?:\+dirty)?\+gcsync[0-9]+")
LINUX_MANIFEST = "update-manifest-linux.json"
MANIFESTS = ("update-manifest.json", LINUX_MANIFEST)
# The files that must carry an identity: the viewer extension, the mods service and its helper, the headless tool.
CARRIERS = re.compile(r"(?:libeawr_viewer\.[^/]*\.(?:dll|so|dylib)|(?:eawr_mods_service|eawr_loadcheck|sim_headless)(?:\.exe)?)$")
SQUASHFS_MAGIC = b"hsqs"
# The Windows player kit holds the Steam stand-in (apps/launcher/src/steam_start.cpp) at its root; Revised Launcher hides
# "Start EAWR from Steam" when the kit lacks it. The stand-in embeds no build identity, so only its presence and mark are checked.
WINDOWS_PLAYER = re.compile(r"-windows-x64-player\.zip$")
STAND_IN = "eawr_steam_start.exe"
# The Mac app is built by the public repository's job from the public tag, so its build identity is its own and it never
# meets a player of another platform, online or on the LAN: its files must name one unchanged build, not the build of
# the other archives.
MAC_APP = re.compile(r"-macos-arm64\.zip$")
MAC_MANIFEST = update_manifest.MACOS_MANIFEST_NAME
STAND_IN_MARK = b"EAWR-STEAM-STANDIN"


def identities(data: bytes) -> set[str]:
    return {match.decode() for match in IDENTITY.findall(data)}


def squashfs_offset(image: Path) -> int:
    """Where the file system starts in an AppImage: the end of its ELF section table."""
    with image.open("rb") as stream:
        head = stream.read(64)
        if len(head) < 64 or head[:4] != b"\x7fELF" or head[4] != 2 or head[5] != 1:
            raise ValueError(f"{image.name} is not a 64-bit AppImage")
        table = int.from_bytes(head[40:48], "little")
        offset = table + int.from_bytes(head[58:60], "little") * int.from_bytes(head[60:62], "little")
        stream.seek(offset)
        if stream.read(4) != SQUASHFS_MAGIC:
            raise ValueError(f"{image.name} has no squashfs image at its end")
    return offset


def extract_appimage(image: Path, work: Path, folder: Path) -> None:
    """Unpack an AppImage with its own runtime (`--appimage-extract`) into `folder`; the image is copied first, so the release
    folder gets no execute bit and no squashfs-root."""
    copy = work / "image.AppImage"
    shutil.copyfile(image, copy)
    copy.chmod(0o755)
    subprocess.run([str(copy), "--appimage-extract"], cwd=work, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    (work / "squashfs-root").rename(folder)


def archive_files(path: Path):
    """(name, bytes) of every file in a release archive that must carry an identity."""
    if path.suffix == ".zip":
        with zipfile.ZipFile(path) as archive:
            for name in archive.namelist():
                if CARRIERS.search(name):
                    yield name, archive.read(name)
        return
    tool = shutil.which("unsquashfs")
    if tool is None and not sys.platform.startswith("linux"):
        raise ValueError(f"{path.name} cannot be read: install squashfs-tools (unsquashfs)")
    offset = squashfs_offset(path)
    with tempfile.TemporaryDirectory(prefix="eawr-release-builds-") as temporary:
        folder = Path(temporary) / "image"
        if tool is None:
            # Linux without squashfs-tools (the build host has none): the AppImage unpacks itself, no FUSE needed.
            extract_appimage(path, Path(temporary), folder)
        else:
            subprocess.run([tool, "-q", "-n", "-no-xattrs", "-d", str(folder), "-o", str(offset), str(path)], check=True,
                           stdout=subprocess.DEVNULL)
        for file in sorted(folder.rglob("*")):
            name = file.relative_to(folder).as_posix()
            if CARRIERS.search(name) and file.is_file() and not file.is_symlink():
                yield name, file.read_bytes()


def stand_in_problem(path: Path) -> str | None:
    """Why a Windows player zip has no usable Steam stand-in (a file named eawr_steam_start.exe, with its mark, at the kit root)."""
    with zipfile.ZipFile(path) as archive:
        roots = [name for name in archive.namelist() if name.count("/") == 1 and name.endswith("/" + STAND_IN)]
        if not roots:
            return f"{path.name}: the Steam stand-in {STAND_IN} is missing from the player kit"
        if STAND_IN_MARK not in archive.read(roots[0]):
            return f"{path.name}: {STAND_IN} does not carry the stand-in mark the launcher checks"
    return None


def mac_manifest_problems(release: Path, builds: dict[str, set[str]]) -> list[str]:
    """Why the Mac app and its update manifest do not belong together. `builds`: the identities in each Mac app of the folder."""
    file = release / MAC_MANIFEST
    if not file.is_file():
        return [f"{MAC_MANIFEST} is missing: Mac launchers would not see {name} (tools/release/update_manifest.py --mac-app)"
                for name in sorted(builds)]
    if not builds:
        return [f"{MAC_MANIFEST} has no Mac app beside it"]
    try:
        manifest = json.loads(file.read_text(encoding="utf-8"))
        update_manifest.validate_macos(manifest)
        name = manifest["archive"]["name"]
        if name not in builds:
            return [f"{MAC_MANIFEST} names {name}, which is not in the folder"]
        rebuilt = update_manifest.build_macos(release / name, manifest["version"], manifest["build_id"], manifest["channel"], manifest["notes"])
    except ValueError as error:
        return [f"{MAC_MANIFEST}: {error}"]
    problems = [] if rebuilt == manifest else [f"{MAC_MANIFEST} does not describe {name}"]
    return problems + [f"{MAC_MANIFEST}: build_id {manifest['build_id']} is not the build of {name} ({identity})"
                       for identity in sorted(builds[name]) if identity.split("+")[1] != manifest["build_id"]]


def label_problems(name: str, found: set[str], label: str) -> list[str]:
    """Why an archive's programs would not show `label` in the launcher's header."""
    return [f"{name}: {identity} {problem}" for identity in sorted(found)
            if (problem := release_version.identity_problem(identity, label))]


def feed_versions(release: Path) -> dict[str, tuple]:
    """(tag, version) of every update manifest in the folder: what the launcher's update check offers."""
    versions = {}
    for name in (*MANIFESTS, MAC_MANIFEST):
        if (release / name).is_file():
            manifest = json.loads((release / name).read_text(encoding="utf-8"))
            if isinstance(manifest, dict):
                versions[name] = (manifest.get("tag"), manifest.get("version"))
    return versions


def check(release: Path, tag: str | None = None) -> tuple[list[str], list[str]]:
    """(one line for each archive, problems). No problems means one build for the whole release, and every program and update
    manifest names the release's version: `tag`, or the version of update-manifest.json when no tag is given."""
    lines, problems, builds, mac_builds = [], [], {}, {}
    feeds = feed_versions(release)
    label = tag.removeprefix("v") if tag else feeds.get(MANIFESTS[0], (None, None))[1]
    if label:
        problems += [f"{name}: tag {given[0]} and version {given[1]} are not those of v{label}"
                     for name, given in feeds.items() if given != ("v" + label, label)]
    elif MANIFESTS[0] in feeds:
        problems.append(f"{MANIFESTS[0]} names no version")
    archives = sorted(path for path in release.iterdir() if path.suffix in (".zip", ".AppImage"))
    if not archives:
        problems.append(f"no release archives in {release}")
    for path in archives:
        if path.suffix == ".zip" and WINDOWS_PLAYER.search(path.name):
            problem = stand_in_problem(path)
            if problem:
                problems.append(problem)
        found, carriers = set(), 0
        for name, data in archive_files(path):
            carriers += 1
            own = identities(data)
            if len(own) != 1:
                problems.append(f"{path.name}: {name} carries {len(own)} build identities, not one")
            found |= own
        if carriers == 0:
            problems.append(f"{path.name}: no file with a build identity")
        lines.append(f"{path.name}: {', '.join(sorted(found)) or 'none'}")
        if label:
            problems += label_problems(path.name, found, label)
        mac = MAC_APP.search(path.name)
        if mac:
            mac_builds[path.name] = found
        if mac and len(found) > 1:
            problems.append(f"{path.name}: its files are from different builds ({', '.join(sorted(found))})")
        for identity in found:
            if not mac:
                builds.setdefault(identity, []).append(path.name)
            if "+dirty" in identity:
                problems.append(f"{path.name}: built from a changed tree ({identity})")
    if len(builds) > 1:
        problems.append("the archives are from different builds, so their players cannot join each other: "
                        + "; ".join(f"{identity} in {', '.join(names)}" for identity, names in sorted(builds.items())))
    has_appimage = any(path.suffix == ".AppImage" for path in archives)
    for name in MANIFESTS:
        file = release / name
        if not file.is_file():
            # A preview may come without the Linux files, then also without their manifest.
            if name != LINUX_MANIFEST or has_appimage:
                problems.append(f"{name} is missing")
            continue
        if name == LINUX_MANIFEST and not has_appimage:
            problems.append(f"{name} has no AppImage beside it")
        build_id = json.loads(file.read_text(encoding="utf-8")).get("build_id")
        for identity, names in sorted(builds.items()):
            if identity.split("+")[1] != build_id:
                problems.append(f"{name}: build_id {build_id} is not the build of {', '.join(names)} ({identity})")
    return lines, problems + mac_manifest_problems(release, mac_builds)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("release", type=Path, help="the folder with the release archives and update manifests")
    parser.add_argument("--tag", help="the release tag every file must report (default: the version in update-manifest.json)")
    arguments = parser.parse_args(argv)
    try:
        lines, problems = check(arguments.release, arguments.tag)
    except (OSError, ValueError, zipfile.BadZipFile, subprocess.CalledProcessError) as error:
        print(f"release builds: {error}", file=sys.stderr)
        return 2
    for line in lines:
        print(line)
    for problem in problems:
        print(f"PROBLEM: {problem}", file=sys.stderr)
    if not problems:
        print("release builds: one build in every archive, every program reports the release's version")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
