#!/usr/bin/env python3
"""Upload the assets of a release to its draft GitHub release, only when Windows and Linux are one build.

    python tools/release/upload_release.py <tag> <release folder> --repo <owner/name> [--dry-run]

The gate before `gh release upload` (docs/releasing.md, "Cutting a release"): it runs the checks of
check_release_builds.py on the folder (every archive and update manifest names one build, nothing missing) and refuses
to upload when any of them fails. Then it uploads every archive, update manifest and SHA256SUMS.txt of the folder to the
draft release `<tag>` without --clobber. It creates, publishes and deletes nothing else. `--dry-run` runs the check and
prints the gh command.

Exit codes: 0 done (or dry run), 2 usage or an archive that cannot be read, 3 the release is not one build, 4 gh failed.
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

ASSET_SUFFIXES = (".zip", ".AppImage")
ASSET_NAMES = ("SHA256SUMS.txt", *check_release_builds.MANIFESTS)


def assets(folder: Path) -> list[Path]:
    return sorted(path for path in folder.iterdir()
                  if path.is_file() and (path.suffix in ASSET_SUFFIXES or path.name in ASSET_NAMES))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("tag", help="the tag of the draft release, for example v0.3.15")
    parser.add_argument("folder", type=Path, help="the folder with the release archives, update manifests and sums")
    parser.add_argument("--repo", required=True, help="owner/name of the repository that holds the draft release")
    parser.add_argument("--dry-run", action="store_true", help="check and print the gh command, upload nothing")
    arguments = parser.parse_args(argv)
    try:
        lines, problems = check_release_builds.check(arguments.folder)
    except (OSError, ValueError, zipfile.BadZipFile, subprocess.CalledProcessError) as error:
        print(f"upload_release: {error}", file=sys.stderr)
        return 2
    for line in lines:
        print(line)
    if problems:
        for problem in problems:
            print(f"PROBLEM: {problem}", file=sys.stderr)
        print("upload_release: refused, the release is not one build; nothing was uploaded", file=sys.stderr)
        return 3
    files = assets(arguments.folder)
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
