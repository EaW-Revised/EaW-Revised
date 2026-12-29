#!/usr/bin/env python3
"""Upload the assets of a release to its draft GitHub release, only when Windows and Linux are one build.

    python tools/release/upload_release.py <tag> <release folder> --repo <owner/name> [--dry-run] [--without-mac]

The gate before `gh release upload` (docs/releasing.md, "Cutting a release"): it runs the checks of
check_release_builds.py on the folder (every archive and update manifest names one build, nothing missing, and every program of
every platform reports the tag's version with its -preview.N) and refuses to upload when any of them fails. Then it uploads every archive, update manifest, Windows installer (when the folder has
one) and SHA256SUMS.txt of the folder to the draft release `<tag>` without --clobber. It creates, publishes and deletes
nothing else. `--dry-run` runs the check and prints the gh command.

A Windows installer (`*-setup.exe`) goes up only when it is this release's own: named for the tag, listed in
SHA256SUMS.txt with its SHA-256, and carrying a signature. Any other setup file in the folder (a local unsigned build, a
leftover of an earlier tag) refuses the upload.

Every release and preview carries the Mac app (owner 12-28): a folder without `eaw-revised-<tag>-macos-arm64.zip` refuses the
upload, so a cut cannot forget it. `--without-mac` uploads without it, for a release the owner lets go out without a Mac app.

Exit codes: 0 done (or dry run), 2 usage or an archive that cannot be read, 3 the release is not one build of the tag or holds a
setup file that is not this release's signed one, or lacks the Mac app, 4 gh failed.
"""
from __future__ import annotations

import argparse
import subprocess
import sys
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parents[1] / "tools/common"))
import hidden_console  # noqa: E402

hidden_console.install()
import check_release_builds  # noqa: E402
import sign_release  # noqa: E402

ASSET_SUFFIXES = (".zip", ".AppImage", "-setup.exe")
ASSET_NAMES = ("SHA256SUMS.txt", *check_release_builds.MANIFESTS, check_release_builds.MAC_MANIFEST)


def assets(folder: Path) -> list[Path]:
    return sorted(path for path in folder.iterdir()
                  if path.is_file() and (path.name.endswith(ASSET_SUFFIXES) or path.name in ASSET_NAMES))


def setup_problems(tag: str, folder: Path, files: list[Path]) -> list[str]:
    """Why a Windows installer in `files` may not be uploaded; empty when there is none or each one is this release's."""
    setups = [path for path in files if path.name.endswith("-setup.exe")]
    if not setups:
        return []
    try:
        sums = sign_release.read_sums(folder / "SHA256SUMS.txt")
    except (OSError, sign_release.SigningError) as error:
        return [f"{setup.name}: SHA256SUMS.txt cannot be read ({error})" for setup in setups]
    problems = []
    for setup in setups:
        if setup.name != f"eaw-revised-{tag}-windows-x64-setup.exe":
            problems.append(f"{setup.name} is not the installer of {tag}")
        if sums.get(setup.name) != sign_release.sha256_file(setup):
            problems.append(f"{setup.name} is not listed in SHA256SUMS.txt with its SHA-256")
        with setup.open("rb") as stream:
            pe = sign_release.parse_pe(stream.read(65536))
        if pe is None or not pe.signed:
            problems.append(f"{setup.name} is not signed")
    return problems


def mac_problems(tag: str, files: list[Path], without_mac: bool = False) -> list[str]:
    """No Mac app, or one of another tag: its build is not compared with the other archives, so its name is checked."""
    wanted = f"eaw-revised-{tag}-macos-arm64.zip"
    apps = [path.name for path in files if check_release_builds.MAC_APP.search(path.name)]
    if not apps and not without_mac:
        return [f"{wanted} is missing: add the Mac app (docs/releasing.md, \"The Mac app\") or pass --without-mac"]
    return [f"{name} is not the Mac app of {tag}" for name in apps if name != wanted]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("tag", help="the tag of the draft release, for example v0.3.15")
    parser.add_argument("folder", type=Path, help="the folder with the release archives, update manifests and sums")
    parser.add_argument("--repo", required=True, help="owner/name of the repository that holds the draft release")
    parser.add_argument("--dry-run", action="store_true", help="check and print the gh command, upload nothing")
    parser.add_argument("--without-mac", action="store_true", help="upload although the folder has no Mac app (the owner's call)")
    arguments = parser.parse_args(argv)
    try:
        lines, problems = check_release_builds.check(arguments.folder, arguments.tag)
    except (OSError, ValueError, zipfile.BadZipFile, subprocess.CalledProcessError) as error:
        print(f"upload_release: {error}", file=sys.stderr)
        return 2
    for line in lines:
        print(line)
    if problems:
        for problem in problems:
            print(f"PROBLEM: {problem}", file=sys.stderr)
        print("upload_release: refused, the release is not one build of this tag; nothing was uploaded", file=sys.stderr)
        return 3
    files = assets(arguments.folder)
    stray = mac_problems(arguments.tag, files, arguments.without_mac)
    if stray:
        for problem in stray:
            print(f"PROBLEM: {problem}", file=sys.stderr)
        print("upload_release: refused, the folder does not hold this release's Mac app; nothing was uploaded", file=sys.stderr)
        return 3
    problems = setup_problems(arguments.tag, arguments.folder, files)
    if problems:
        for problem in problems:
            print(f"PROBLEM: {problem}", file=sys.stderr)
        print("upload_release: refused, the folder holds a Windows installer that is not this release's signed one; "
              "nothing was uploaded", file=sys.stderr)
        return 3
    command = ["gh", "release", "upload", arguments.tag, *map(str, files), "--repo", arguments.repo]
    if arguments.dry_run:
        print("dry run: " + " ".join(command))
        return 0
    try:
        failed = subprocess.run(command, check=False).returncode != 0
    except OSError as error:  # gh is not installed or not on PATH
        print(f"upload_release: cannot run gh: {error}", file=sys.stderr)
        return 4
    if failed:
        print("upload_release: gh release upload failed", file=sys.stderr)
        return 4
    print(f"upload_release: {len(files)} files uploaded to {arguments.tag}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
