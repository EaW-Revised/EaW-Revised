#!/usr/bin/env python3
"""The one release version (config/release-version.json) and the rules that derive every other version string.

CMake reads the same file (cmake/EawrReleaseVersion.cmake), so the project version, the mods service version and the
default build identity follow it. A kit label is `<version>-preview.<P>.kit.<N>`: P is the last published preview of that
version (0 before the first one) and N the kit number, so a kit ranks above the preview it follows and below the next one
(0.3.16-preview.2 < 0.3.16-preview.2.kit.6 < 0.3.16-preview.3 < 0.3.16). A kit version adds the first eight characters of the
kit commit; a release tag is `v` plus the version.

A build reports its label (`game_release`, the launcher's header) only when the label has one of these forms, else the plain
version. A kit or preview that calls itself plain 0.3.16 is refused by cut_kit.py, finish_kit.py, publish_kit.py,
check_release_builds.py and upload_release.py.

  python tools/release/release_version.py                # print the version
  python tools/release/release_version.py check-tag v0.3.3      # also accepts a release candidate, v0.3.3-rc1
  python tools/release/release_version.py label -preview.2.kit.6   # print the kit label for a suffix
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
VERSION_FILE = ROOT / "config" / "release-version.json"
# <major>.<minor>.<patch>, or a hotfix <major>.<minor>.<patch>.<n> (n from 1 to 999) on a stable release branch.
VERSION = re.compile(r"\d+\.\d+\.\d+(?:\.[1-9][0-9]{0,2})?")
# The rule CMake (EAWR_KIT_LABEL) and package_release.py apply to a kit label.
LABEL = re.compile(r"[A-Za-z0-9._-]{1,32}")
# Prerelease numbers are positive and limited to three digits, as for release candidates.
CANDIDATE = re.compile(r"-(?:rc|preview\.)[1-9][0-9]{0,2}")
KIT = re.compile(r"-preview\.(?:0|[1-9][0-9]{0,2})\.kit\.[1-9][0-9]{0,2}")
SUFFIX = re.compile(r"[A-Za-z0-9._-]{0,24}")
BUILD_LABEL = "include/eawr/core/build_label.hpp"  # game_release(): what a build with a label reports


def read(path: Path = VERSION_FILE) -> str:
    data = json.loads(path.read_text(encoding="utf-8-sig"))
    version = data.get("version") if isinstance(data, dict) else None
    if not isinstance(version, str) or not VERSION.fullmatch(version) or set(data) != {"version"}:
        raise ValueError(f"{path.name} must hold exactly {{\"version\": \"<major>.<minor>.<patch>[.<hotfix>]\"}}")
    return version


def is_hotfix(version: str) -> bool:
    """A four-part version (0.3.14.1). A hotfix has no -rc or -preview form."""
    return version.count(".") == 3


def kit_label(suffix: str, version: str | None = None) -> str:
    """The kit label for an operator suffix: the release version followed by the suffix, as one validated string."""
    version = read() if version is None else version
    if not SUFFIX.fullmatch(suffix):
        raise ValueError(f"kit suffix {suffix!r} is invalid: 0-24 characters from A-Z a-z 0-9 . _ -")
    label = version + suffix
    if not LABEL.fullmatch(label):
        raise ValueError(f"kit label {label!r} is invalid: 1-32 characters from A-Z a-z 0-9 . _ -")
    check_kit_label(label, version)
    return label


def check_kit_label(label: str, version: str | None = None) -> None:
    """Refuse a kit label the game would not report: its launcher header would show the plain release version."""
    version = read() if version is None else version
    if not KIT.fullmatch(check_label(label, version)):
        raise ValueError(f"kit label {label!r} is refused: a kit is {version}-preview.<P>.kit.<N> (P = the last published preview of "
                         f"{version}, 0 when there is none); with any other label the launcher shows the plain {version}")


def reported_release(label: str, version: str) -> str:
    """What a build with this label reports as game_release: the rule of game_release() in build_label.hpp."""
    if version and label.startswith(version) and (CANDIDATE.fullmatch(label[len(version):]) or KIT.fullmatch(label[len(version):])):
        return label
    return version


def reports_kit_labels(build_label_source: str) -> bool:
    """Whether a game tree (the text of its build_label.hpp) reports kit labels. An older one reports the plain version for them."""
    return '".kit."' in build_label_source


def identity_label(identity: str) -> str:
    """The label of a build identity as it lies in a binary: a hex digit table may stand directly before it."""
    text = identity.split("+", 1)[0]
    match = re.search(r"\d+\.\d+\.\d+[0-9A-Za-z._-]*$", text)
    return match[0] if match else text


def identity_problem(identity: str, label: str) -> str | None:
    """Why a binary with this identity does not show `label` in the launcher, or None."""
    found = identity_label(identity)
    if found != label:
        return f"calls itself {found}, not {label}"
    version = VERSION.match(label)
    shown = reported_release(label, version[0]) if version else ""
    return None if shown == label else f"is labelled {label}, which the launcher shows as {shown or 'no version'}"


def order_key(version: str) -> tuple:
    """Sort key of a release or kit version, the order of the launcher's update_version.gd: a plain version is above its own
    pre-releases, numbers sort below words, and a longer pre-release is above the shorter one it starts with."""
    number, _, pre = version.partition("-")
    parts = [int(part) for part in number.split(".")]
    words = tuple((0, int(part), "") if part.isdecimal() else (1, 0, part) for part in pre.split(".")) if pre else ()
    return tuple(parts + [0] * (4 - len(parts))), not pre, words


def check_label(label: str, version: str | None = None) -> str:
    """Return the suffix of a kit label, or raise when the label does not start with the release version."""
    version = read() if version is None else version
    if not LABEL.fullmatch(label) or not label.startswith(version):
        raise ValueError(f"kit label {label!r} must start with the release version {version}")
    rest = label[len(version):]
    # A digit, or a dot and a digit, would name another version: 0.3.14.1 is the hotfix, never a kit of 0.3.14.
    if re.match(r"\.?[0-9]", rest):
        raise ValueError(f"kit label {label!r} extends the release version {version} with more digits")
    return rest


def kit_version(label: str, commit: str, version: str | None = None) -> str:
    """The version string of one kit: <label>-<first eight characters of the kit commit>."""
    check_label(label, version)
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise ValueError("the kit commit must be a full lowercase commit hash")
    return f"{label}-{commit[:8]}"


def check_tag(tag: str, version: str | None = None) -> None:
    """A release tag is v<release version>; a three-part version also takes a numbered -rc<N> or -preview.<N>."""
    version = read() if version is None else version
    if tag == "v" + version:
        return
    if not is_hotfix(version) and tag.startswith("v" + version) and CANDIDATE.fullmatch(tag[len(version) + 1:]):
        return
    expected = f"v{version}" if is_hotfix(version) else f"v{version} or v{version}-rc<N> or v{version}-preview.<N>"
    raise ValueError(f"release tag {tag!r} does not match config/release-version.json ({version}); expected {expected}")


def tag_label(tag: str, version: str | None = None) -> str:
    """The label a release cut from this tag carries: the tag without its v (0.3.6 for v0.3.6, 0.3.6-rc1 for v0.3.6-rc1)."""
    check_tag(tag, version)
    return tag[1:]


def main(argv: list[str]) -> int:
    try:
        if not argv:
            print(read())
        elif argv[0] == "check-tag" and len(argv) == 2:
            check_tag(argv[1])
        elif argv[0] == "label" and len(argv) == 2:
            print(kit_label(argv[1]))
        else:
            print(__doc__, file=sys.stderr)
            return 2
    except (OSError, ValueError) as error:
        print(f"release_version: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
