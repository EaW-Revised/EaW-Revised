#!/usr/bin/env python3
"""Package one platform's release archives from a finished build (docs/releasing.md).

Writes one zip into --out:
  eaw-revised-<version>-<platform>-developer.zip  the headless tools (sim_headless, the scanners, benchmarks)
It carries LICENSE, THIRD_PARTY_NOTICES.md and README.md at its top. No game data, fonts or Godot binaries go
in: players supply their own game installation. The separate viewer zip is no longer written (the player
folder holds the viewer project; developers build the viewer themselves).

With --godot (the pinned standard Godot 4.7.2 Windows GUI executable) a Windows build also writes
  eaw-revised-<version>-windows-x64-player.zip  the portable player folder: EAWR.exe (--launcher), the Godot
                                                 runtime (sha256 and identity verified), the viewer project
                                                 pre-imported so a read-only folder works, licences, the player
                                                 guide and a SHA256SUMS of every file in the folder
No retail bytes go in: the player's fonts are extracted into Godot user data at first start.
With --debug (after the Release archives, see docs/releasing.md) it writes only
  eaw-revised-<version>-windows-x64-debug.zip   the same folder built from the Debug configuration: the viewer
                                                 extension and the headless tools with their PDBs, asserts on

Usage:
  python tools/release/package_release.py --build-dir out/build/linux-x64-gcc --platform linux-x64 \\
      --version v0.1.5 --out out/release
"""

from __future__ import annotations

import argparse
import contextlib
import os
import plistlib
import hashlib
import json
import mmap
import re
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path
from typing import Callable, Optional

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "apps" / "viewer" / "tools"))
import export_package  # noqa: E402  (the pinned Godot identity and licence bundling)

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/common"))
from eawr_python_helpers import sha256_file  # noqa: E402
sys.path.insert(0, str(ROOT / "tools"))
import symbol_store  # noqa: E402
sys.path.insert(0, str(ROOT / "tools" / "release"))
import godot_linux_import  # noqa: E402
import launcher_artifact  # noqa: E402
import update_manifest  # noqa: E402
from shader_runtime_package import package as shader_runtime_package  # noqa: E402
from ffmpeg_package import package as movie_decoder_package  # noqa: E402

TOOLS = ("sim_headless", "sim_bench", "path_bench", "asset_scan", "asset_validate", "xml_scan", "scene_scan",
         "sky_scan", "unit_scan", "script_smoke", "hud_movie_prepare")
DOCS = ("LICENSE", "THIRD_PARTY_NOTICES.md")
VIEWER_PROJECT = ROOT / "apps" / "viewer" / "project"
PLATFORMS = {
    "macos-arm64": {"exe": "", "extension": "libeawr_viewer.macos.template_release.arm64.dylib"},
    "linux-x64": {"exe": "", "extension": "libeawr_viewer.linux.template_release.x86_64.so", "player_os": "linux"},
    "linux-arm64": {"exe": "", "extension": "libeawr_viewer.linux.template_release.arm64.so"},
    "windows-x64": {"exe": ".exe", "extension": "libeawr_viewer.windows.template_release.x86_64.dll"},
}


# The player folder (#3961): the launcher exe at its root, the pinned Godot beside it, the viewer project.
PLAYER_LAUNCHER = "EAWR.exe"
PLAYER_GODOT = "godot/Godot_v4.7.2-stable_win64.exe"
# The Linux x64 player (same layout minus the launcher exe): the patched Linux editor build and play.sh at the root.
PLAYER_GODOT_LINUX = "godot/godot.linuxbsd.editor.x86_64"
PLAYER_LAUNCHER_LINUX = "play.sh"
PLAYER_SCRIPT_LINUX = ROOT / "tools/release/play.sh"
LINUX_README_BLOCK = ROOT / "tools/release/readme-linux-player.md"
# Zip entries that must extract executable (a zip written on Windows has no mode bits otherwise).
EXECUTABLE_MODE = 0o755
PLAYER_SUMS = "SHA256SUMS"
REVISED_LAYER_RELPATH = Path("Revised")
REVISED_LAYER_MANIFEST = ROOT / "tools/release/revised-layer-manifest.json"
REVISED_LAYER_README = "The Revised voice and hotkey layer is included and enabled by default."
# The bundled runtime must be byte-identical to the pinned patched build (EAWR fork b6a872469, MSVC lto=full;
# third_party/godot/README.md), not only report its version. The maintainer-only remote-run tooling keeps pinning the
# stock official exe for its probes, so the two pins differ on purpose.
PINNED_GODOT_SHA256 = "c8957f663a24369fa9569851542bb660c7712f73e4d20cc6382c627ac3b53a9d"
# The Linux x64 player engine, still built from fork commit 5b733a90f (tools/engine_pins.json eawr-5b733a90f-linux-x64, glibc 2.38 floor).
PINNED_GODOT_SHA256_LINUX = "3faca5ebc469ee3c2bcee1da59337233660df0c2a644699f04c139da891f0c50"
DEBUG_GUIDE = ROOT / "docs" / "debug-build.md"
PLAYER_GUIDE = ROOT / "docs" / "player-guide.md"
IMPORT_TIMEOUT_SECONDS = 180
IMPORT_OUTPUT_CHARACTERS = 4000  # the end of the import's output in the error message: a Godot error with its stack
# What a pre-imported project must contain so starting it never writes beside the project.
PREIMPORT_FILES = (".godot/extension_list.cfg", ".godot/global_script_class_cache.cfg", ".godot/uid_cache.bin")
# Nothing the game owns may ride along in the player folder.
FORBIDDEN_PLAYER_SUFFIXES = export_package.FORBIDDEN_PCK_SUFFIXES | {".ttf", ".otf", ".meg", ".tga"}


# The build identity string the CMake build-identity module generates: <version>+<40-hex commit>[+dirty]+gcsync<N>.
BUILD_IDENTITY_PATTERN = re.compile(rb"[0-9][A-Za-z0-9_.-]*\+([0-9a-f]{40})((?:\+[A-Za-z0-9_.-]+)*)")


def embedded_identities(binary: Path) -> list[tuple[str, bool]]:
    """Every (commit, dirty) build identity embedded in a binary."""
    with binary.open("rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
        return sorted({(match[1].decode(), b"+dirty" in match[2]) for match in BUILD_IDENTITY_PATTERN.finditer(data)})


def verify_identity(expected: Optional[str], binaries: list[tuple[Path, bool]]) -> None:
    """Refuse binaries built from another commit than the one being packaged (a warm pool tree can carry a stale one).

    binaries is (path, required): a required binary must embed an identity, an optional one only has to match
    when it embeds one. expected None skips the check (library callers); the command line always passes it.
    """
    if expected is None:
        return
    expected = expected.strip().lower()
    if not re.fullmatch(r"[0-9a-f]{40}", expected):
        raise ValueError(f"--expect-identity must be a full 40-character commit hash, not {expected!r}")
    for binary, required in binaries:
        found = embedded_identities(binary)
        if required and not found:
            raise ValueError(f"{binary.name} embeds no build identity (expected commit {expected})")
        for commit, dirty in found:
            if commit != expected or dirty:
                raise ValueError(f"{binary.name} embeds build identity {commit}{'+dirty' if dirty else ''}, "
                                 f"not the packaged commit {expected}: rebuild it (a warm tree keeps a stale identity)")


KIT_LABEL_FILE = ROOT / "tools" / "release" / "kit-label.txt"
KIT_LABEL_RULE = "the kit label must be 1-32 characters from A-Z a-z 0-9 . _ - (no spaces, paths or quotes)"


def read_kit_label(path: Path = KIT_LABEL_FILE) -> str:
    """The kit a release is cut as: the first line of tools/release/kit-label.txt, '' when the cut has no file.

    The offload build scripts pass the same line to CMake as EAWR_KIT_LABEL; this packager builds nothing and only
    checks the binaries against it.
    """
    if not path.is_file():
        return ""
    # utf-8-sig: a file saved by PowerShell may start with a byte order mark, which the offload scripts' reader drops.
    lines = path.read_text(encoding="utf-8-sig").splitlines()
    label = lines[0].strip() if lines else ""
    if label and not re.fullmatch(r"[A-Za-z0-9._-]{1,32}", label):
        raise ValueError(f"kit label {label!r} in {path.name} is invalid: {KIT_LABEL_RULE}")
    return label


def release_label(version: str) -> str:
    """The label a package must carry: kit-label.txt's, or in a tree without that file (the public tag, where the Mac app is
    built) the version of the release tag. A build that got no label would report plain 0.3.16 for v0.3.16-preview.2."""
    return read_kit_label() or (version[1:] if version.startswith("v") else "")


def verify_kit_label(label: str, binaries: list[tuple[Path, bool]]) -> None:
    """A cut that carries a kit label must ship binaries whose identity starts with it (a warm tree keeps an old one)."""
    if not label:
        return
    # The identity string is not NUL-delimited: in the real binaries it follows the hex digit table ("...6789abcdef")
    # directly. So the label starts either after a character outside the label alphabet or right after that table;
    # any other label character before it means a longer, different label (10.3.2g is not 0.3.2g).
    # Residual: a label that begins with the table's last character 'f' cannot be told from the table glued to a
    # shorter label. Accepted: the label is the committed kit-label.txt and the identity always starts with it.
    prefix = re.compile(rb"(?:(?<![A-Za-z0-9_.-])|(?<=0123456789abcdef))" + re.escape(label.encode())
                        + rb"\+[0-9a-f]{40}")
    for binary, required in binaries:
        with binary.open("rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
            if BUILD_IDENTITY_PATTERN.search(data) and not prefix.search(data):
                raise ValueError(f"{binary.name} embeds a build identity without the kit label {label}: rebuild it "
                                 f"from the cut commit (a warm tree keeps a stale one)")


def identity_binaries(spec: dict, build_dir: Path, configuration: str, launcher: Optional[Path],
                      mods_service: Optional[Path]) -> list[tuple[Path, bool]]:
    binaries = [(VIEWER_PROJECT / "bin" / spec["extension"], True)]
    if mods_service is not None:
        binaries.append((mods_service, True))
        loadcheck = mods_service.parent / ("eawr_loadcheck" + spec["exe"])
        if loadcheck.is_file():
            binaries.append((loadcheck, False))
    if launcher is not None:
        binaries.append((launcher, False))
    binaries += [(find_tool(build_dir, name, spec["exe"], configuration), False) for name in TOOLS]
    return binaries


def warn_missing_movie_decoder(public: bool, movie_decoder: Optional[Path]) -> None:
    if public and movie_decoder is None:
        print("package_release: warning: this public package has no movie decoder (--movie-decoder): movies play only through the "
              "player's own Bink DLL on Windows or a converted cache", file=sys.stderr)


def reject_payload_leftovers(folder: Path, allowed_pdbs: frozenset[str] = frozenset()) -> None:
    """No import leftover (~*) and no PDB beyond the allowed ones may ride in an archive payload."""
    for path in sorted(folder.rglob("*")):
        relative = path.relative_to(folder).as_posix()
        if path.is_file() and (path.name.startswith("~") or (path.suffix.lower() == ".pdb" and relative not in allowed_pdbs)):
            raise ValueError(f"the package payload would carry a build leftover or private symbols: {relative}")


def find_tool(build_dir: Path, name: str, suffix: str, configuration: str = "Release") -> Path:
    for candidate in (build_dir / "apps" / name / (name + suffix),
                      build_dir / "apps" / name / configuration / (name + suffix)):
        if candidate.is_file():
            return candidate
    raise FileNotFoundError(f"{name}{suffix} not built under {build_dir}/apps/{name}")


def add_docs(archive: zipfile.ZipFile, top: str, readme: str) -> None:
    for name in DOCS:
        archive.write(ROOT / name, f"{top}/{name}")
    archive.write(ROOT / "tools" / "release" / readme, f"{top}/README.md")


def godot_import(godot: Path, project: Path) -> Optional[str]:
    """Let the pinned Godot write the project's .godot metadata once, headless, at packaging time.

    The exit code proves nothing (the viewer's host node may stop the run itself); preimport_project checks
    the files. Returns the tail of the output for its error message.

    The output goes to a file: a process that Godot leaves behind keeps a pipe open, and on Windows subprocess.run then
    waits for it without end, even after its timeout (#9457).
    """
    with tempfile.TemporaryFile() as output:
        result = subprocess.run(export_package.godot_command(godot, "--headless", "--path", str(project), "--import"),
                                stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT,
                                timeout=IMPORT_TIMEOUT_SECONDS, check=False)
        output.seek(0)
        text = output.read().decode("utf-8", errors="replace").replace("\r\n", "\n")
    return f"exit {result.returncode}: {text[-IMPORT_OUTPUT_CHARACTERS:]}"


def is_linux_player(spec: dict) -> bool:
    return spec.get("player_os") == "linux"


def player_engine(spec: dict) -> tuple[str, str]:
    """(relative path in the player folder, pinned SHA-256) of the engine this platform's player ships."""
    if is_linux_player(spec):
        return PLAYER_GODOT_LINUX, PINNED_GODOT_SHA256_LINUX
    return PLAYER_GODOT, PINNED_GODOT_SHA256


LINUX_PLAYER_FLOOR = ROOT / "config" / "linux-player-floor.json"


def validate_linux_viewer(source: Path, expect_commit: Optional[str], floor_file: Path = LINUX_PLAYER_FLOOR) -> None:
    """Refuse a Linux viewer extension that is not the verified output of the native Linux viewer leg.

    The leg writes manifest.json beside the .so (tools/offload/linux_viewer_manifest.py). Here: the manifest must exist and
    name this file, the SHA-256 must match the bytes, the build commit must be the packaged commit, and the .so's own glibc and
    GLIBCXX needs (read from the file, not trusted from the manifest) must be within config/linux-player-floor.json.
    """
    import json as _json
    # Imported here: only the Linux player package needs it.
    import linux_glibc_floor
    manifest_path = source.parent / "manifest.json"
    try:
        manifest = _json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise ValueError(f"the Linux viewer extension has no readable manifest.json beside it ({manifest_path}): {error}")
    if manifest.get("file") != source.name:
        raise ValueError(f"manifest.json describes {manifest.get('file')!r}, not {source.name}")
    if manifest.get("sha256") != sha256_file(source):
        raise ValueError(f"{source.name} does not match the sha256 in its manifest.json (changed after the viewer leg)")
    if expect_commit is not None and manifest.get("commit") != expect_commit:
        raise ValueError(f"{source.name} was built from {manifest.get('commit')}, not the packaged commit {expect_commit}")
    floor = _json.loads(floor_file.read_text(encoding="utf-8"))
    try:
        info = linux_glibc_floor.inspect(source)
    except linux_glibc_floor.ElfError as error:
        raise ValueError(f"{source.name} is not a readable Linux library: {error}")
    problems = linux_glibc_floor.check(info, floor["glibc"], floor["glibcxx"],
                                       linux_glibc_floor.DEFAULT_NEEDED + tuple(floor.get("online_needed", ())))
    if problems:
        raise ValueError(f"{source.name} is outside the Linux player floor ({floor_file.name}): " + "; ".join(problems))


def install_viewer_extension(spec: dict, source: Optional[Path], expect_commit: Optional[str] = None) -> None:
    """Place a separately built viewer extension (the Linux .so from the native Linux viewer leg) in the project's bin/.

    The Linux extension is not built by the cross route that packages the player, so it arrives as an input path. Its
    build identity is then checked like any other shipped binary (identity_binaries).
    """
    if source is None:
        return
    if not source.is_file():
        raise FileNotFoundError(f"--linux-viewer does not exist: {source}")
    if source.name != spec["extension"]:
        raise ValueError(f"the viewer extension for this platform must be named {spec['extension']}, not {source.name}")
    validate_linux_viewer(source, expect_commit)
    target = VIEWER_PROJECT / "bin" / spec["extension"]
    target.parent.mkdir(parents=True, exist_ok=True)
    if source.resolve() != target.resolve():
        shutil.copyfile(source, target)


def pinned_runtime_identity(godot: Path, commit: str = export_package.PINNED_GODOT_FORK_COMMIT) -> tuple[str, str]:
    """The identity of the shipped exe without running it (a Linux host cannot run the Windows one, and must not need Wine).

    The caller has checked the exe's SHA-256 against the pin; the fork commit that pin was built from must also be embedded
    in the bytes, so a pin that moved without the identity constant (or the reverse) is refused.
    """
    pattern = re.compile(re.escape(commit.encode("ascii")) + b"[0-9a-f]{%d}" % (40 - len(commit)))
    with godot.open("rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
        if not pattern.search(data):
            raise ValueError(f"{godot.name} does not embed the pinned fork commit {commit}")
    return f"4.7.2.stable.eawr.{commit}", export_package.PINNED_GODOT_VERSION


def preimport_project(godot: Path, project: Path, importer: Callable[[Path, Path], Optional[str]] = godot_import) -> None:
    """Generate .godot beside a staged project, so a read-only player folder starts without writing.

    The editor layout the import also creates is dropped: only the files a run reads stay.
    """
    output = importer(godot, project)
    shutil.rmtree(project / ".godot" / "editor", ignore_errors=True)
    for leftover in (project / "bin").glob("~*"):  # the patched Godot's import copies the extension and its PDB there
        leftover.unlink()
    missing = [name for name in PREIMPORT_FILES if not (project / name).is_file()]
    if missing:
        raise RuntimeError(f"the pre-import did not produce {', '.join(missing)}" + (f" ({output})" if output else ""))


def stage_revised_layer(folder: Path, source: Optional[Path], allow_missing: bool, public: bool) -> bool:
    """Stage the layer; public packages require the exact reviewed files and bytes."""
    if source is None or not source.is_dir():
        message = "Revised layer source is missing; set --revised-layer or EAWR_REVISED_LAYER_DIR"
        if public or not allow_missing:
            raise FileNotFoundError(message)
        print(f"package_release: warning: {message}", file=sys.stderr)
        return False
    if not all((source / "Data" / name).is_dir() for name in ("Audio", "XML")):
        raise ValueError("Revised layer source must contain Data/Audio and Data/XML")
    if any(path.is_symlink() for path in source.rglob("*")):
        raise ValueError("Revised layer source must not contain symlinks")
    target = folder / REVISED_LAYER_RELPATH
    before = {p.relative_to(source): (p.stat().st_size, sha256_file(p)) for p in source.rglob("*") if p.is_file()}
    if not before:
        raise ValueError("Revised layer source contains no files")
    if public:
        manifest = json.loads(REVISED_LAYER_MANIFEST.read_text(encoding="utf-8"))
        expected = {Path(name): (entry["size"], entry["sha256"])
                    for name, entry in manifest["files"].items()}
        if manifest.get("schema") != 1 or before != expected:
            raise ValueError("public Revised layer differs from the reviewed file manifest")
    shutil.copytree(source, target)
    after = {p.relative_to(target): (p.stat().st_size, sha256_file(p)) for p in target.rglob("*") if p.is_file()}
    if before != after:
        raise ValueError("Revised layer copy verification failed (file count, sizes or hashes differ)")
    return True


def reviewed_layer_art(folder: Path) -> frozenset[str]:
    """Player-relative paths of the staged layer textures equal to their reviewed manifest rows: the project's own UI art,
    the only textures a player folder may carry."""
    rows = json.loads(REVISED_LAYER_MANIFEST.read_text(encoding="utf-8"))["files"]
    staged = folder / REVISED_LAYER_RELPATH
    return frozenset((REVISED_LAYER_RELPATH / name).as_posix() for name, row in rows.items()
                     if name.endswith(".tga") and (staged / name).is_file() and sha256_file(staged / name) == row["sha256"])


def archive_stem(version: str, platform: str) -> str:
    """Keep archive and top-folder names within the shipped updater's name limit.

    Normal release names stay unchanged. Long kit labels retain a readable
    prefix plus a digest of the full version; manifest/build identities keep
    the complete version and commit.
    """
    budget = update_manifest.NAME_LENGTH - len(f"eaw-revised--{platform}-player.zip")
    if len(version) > budget:
        digest = hashlib.sha256(version.encode("utf-8")).hexdigest()[:12]
        version = version[:budget - len(digest) - 1].rstrip(".-") + "-" + digest
    return f"eaw-revised-{version}-{platform}"


def pinned_launcher_files(artifact: Path) -> frozenset[str]:
    """The player-relative paths (launcher/<entry>) of the pinned launcher artifact's files."""
    with zipfile.ZipFile(artifact) as archive:
        return frozenset(f"launcher/{name}" for name in archive.namelist() if not name.endswith("/"))


def build_player(stem: str, spec: dict, out: Path, godot: Path, launcher: Optional[Path],
                 importer: Callable[[Path, Path], Optional[str]] = godot_import,
                 debug_build_dir: Optional[Path] = None, mods_service: Optional[Path] = None,
                 manager_artifact: Optional[Path] = None,
                 launcher_pin: Path = launcher_artifact.DEFAULT_PIN, with_mods_manager: bool = False,
                 shader_runtime: Optional[Path] = None, revised_layer: Optional[Path] = None,
                 allow_missing_revised_layer: bool = False, public: bool = False,
                 readme_note: str = "", import_godot: Optional[Path] = None, movie_decoder: Optional[Path] = None) -> Path:
    """The portable Windows player folder as a zip: launcher slot, pinned Godot GUI runtime, pre-imported project.

    With import_godot (the pinned official Linux editor, tools/release/godot_linux_import.py) a Linux host writes the project's
    .godot metadata with that editor; the shipped Windows exe is then only copied and identified by its pin, never run.

    With debug_build_dir (the Debug configuration of the root build) the same folder is written as the debug
    variant: the viewer project's current extension must be the Debug one and carry its PDB, and the headless tools
    of that build ride along in tools/ with their PDBs (docs/debug-build.md ships as DEBUG-BUILD.md).
    """
    if (VIEWER_PROJECT / "cross-build-rig-only.json").exists():
        raise ValueError("cross-built viewer artifacts are for rig runs only")
    debug = debug_build_dir is not None
    linux = is_linux_player(spec)
    player_godot, pinned_sha = player_engine(spec)
    if godot.name.casefold() != Path(player_godot).name.casefold():
        raise ValueError(f"--godot must be the standard GUI executable {Path(player_godot).name} (no console companion)")
    if linux and (debug or launcher is not None or with_mods_manager or shader_runtime is not None):
        raise ValueError("the Linux x64 player has no launcher, mods manager, shader runtime or debug variant")
    observed = sha256_file(godot)
    if observed != pinned_sha:
        raise ValueError(f"{godot.name} sha256 {observed} is not the pinned patched build {pinned_sha}")
    if linux:
        # The shipped Linux engine runs on the packaging host, so it writes the project metadata itself (no official editor).
        identity, _ = pinned_runtime_identity(godot, export_package.PINNED_GODOT_FORK_COMMIT_LINUX)
        if import_godot is not None:
            importer = godot_linux_import.importer(import_godot)
    elif import_godot is not None:
        identity, _ = pinned_runtime_identity(godot)
        importer = godot_linux_import.importer(import_godot)
    else:
        identity, _ = export_package.validate_godot_identity(godot)
    extension = VIEWER_PROJECT / "bin" / spec["extension"]
    if not extension.is_file():
        raise FileNotFoundError(f"viewer extension not built: {extension}")
    variant = "debug" if debug else "player"
    top = f"{stem}-{variant}"
    extension_pdb = extension.with_suffix(".pdb")
    if debug and not extension_pdb.is_file():
        raise FileNotFoundError(f"the debug viewer extension has no PDB beside it: {extension_pdb}")
    with tempfile.TemporaryDirectory(prefix=f"eawr-{variant}-") as temporary:
        if with_mods_manager:
            cache = Path(temporary) / "manager-cache"
            cache.mkdir()
            manager_artifact = launcher_artifact.prepare(mods_service, launcher, manager_artifact, launcher_pin, cache)
        folder = Path(temporary) / top
        project = folder / "project"
        for path in sorted(VIEWER_PROJECT.rglob("*")):
            relative = path.relative_to(VIEWER_PROJECT)
            if not path.is_file() or ".godot" in relative.parts:
                continue
            if not debug and path.suffix.lower() == ".pdb":
                continue
            if relative.parts[0] == "bin" and path.name != spec["extension"] and not (debug and path == extension_pdb):
                continue  # another platform's extension, or build leftovers
            if relative.as_posix() in ("common/eawr_bink_helper.exe", "common/eawr_shader_helper.exe"):
                continue  # a source tree's; an installed game starts EAWR.exe for them (docs/behaviour/shader-helper.md, SHP-10)
            (project / relative).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, project / relative)
        (folder / "godot").mkdir()
        shutil.copyfile(godot, folder / player_godot)
        launcher_sha = None
        if linux:
            shutil.copyfile(PLAYER_SCRIPT_LINUX, folder / PLAYER_LAUNCHER_LINUX)
            for name in (player_godot, PLAYER_LAUNCHER_LINUX):  # copyfile drops the mode; the import below runs the engine
                (folder / name).chmod(EXECUTABLE_MODE)
        elif launcher is not None:
            shutil.copyfile(launcher, folder / PLAYER_LAUNCHER)
            launcher_sha = sha256_file(launcher)
        else:
            print(f"package_release: no --launcher: the player zip has no {PLAYER_LAUNCHER} yet", file=sys.stderr)
        launcher_files: frozenset[str] = frozenset()
        if with_mods_manager:
            shutil.copyfile(launcher_artifact.require_start_stub(launcher.parent), folder / "Revised Launcher.exe")
            if not debug:
                # The Steam stand-in beside the launcher exes: Revised Launcher offers "Start EAWR from Steam" only when the kit holds it.
                shutil.copyfile(launcher_artifact.require_steam_stand_in(launcher.parent), folder / launcher_artifact.STEAM_STAND_IN)
            launcher_artifact.install_manager(folder, mods_service, manager_artifact, launcher_pin)
            # The pinned launcher artifact (SHA-256 checked against config/launcher-pin.json) may ship its own images,
            # e.g. launcher/revised-logo.png since 0.1.41: exactly its files are exempt from the suffix rule below.
            launcher_files = pinned_launcher_files(manager_artifact)
        preimport_project(folder / player_godot, project, importer)
        for name in ("LICENSE", "THIRD_PARTY_NOTICES.md"):
            shutil.copyfile(ROOT / name, folder / name)
        if linux:
            # The Linux block leads: the guide's Start section below it describes the Windows launcher.
            guide = PLAYER_GUIDE.read_text(encoding="utf-8")
            (folder / "README.md").write_text(LINUX_README_BLOCK.read_text(encoding="utf-8").strip() + "\n\n---\n\n" + guide,
                                              encoding="utf-8", newline="\n")
        else:
            shutil.copyfile(PLAYER_GUIDE, folder / "README.md")
        if readme_note:
            with (folder / "README.md").open("a", encoding="utf-8", newline="\n") as readme:
                readme.write(f"\n{readme_note}\n")
        included_layer = stage_revised_layer(folder, revised_layer, allow_missing_revised_layer, public)
        if included_layer:
            with (folder / "README.md").open("a", encoding="utf-8", newline="\n") as readme:
                readme.write(f"\n{REVISED_LAYER_README}\n")
        tool_sha256: dict[str, str] = {}
        if debug:
            shutil.copyfile(DEBUG_GUIDE, folder / "DEBUG-BUILD.md")
            (folder / "tools").mkdir()
            for name in TOOLS:
                binary = find_tool(debug_build_dir, name, spec["exe"], "Debug")
                symbols = binary.with_suffix(".pdb")
                if not symbols.is_file():
                    raise FileNotFoundError(f"the debug tool has no PDB beside it: {symbols}")
                shutil.copyfile(binary, folder / "tools" / binary.name)
                shutil.copyfile(symbols, folder / "tools" / symbols.name)
                tool_sha256[binary.name] = sha256_file(binary)
        export_package.bundle_licenses(folder)
        if movie_decoder is not None:
            with (folder / "README.md").open("a", encoding="utf-8", newline="\n") as readme:
                readme.write(f"\n{movie_decoder_package.credit()}\n")
            # Beside the viewer's own library, the only folder it loads the movie decoder from.
            movie_decoder_package.stage(movie_decoder, "linux-x64" if linux else "windows-x64", project / "bin", folder)
        if shader_runtime is not None:
            # Verify the exact third-party file set. These DLLs have upstream
            # identities, and never exempt project binaries from verify_identity.
            shader_runtime_package.stage(shader_runtime, folder / "shader-runtime")
            shutil.copyfile(folder / "shader-runtime" / "SOURCE-OFFER.md", folder / "SHADER_RUNTIME_SOURCE-OFFER.md")
        runtime = {
            "schema": "eawr-player-runtime/1",
            "variant": variant,
            "godot_identity": identity,
            "godot_sha256": sha256_file(godot),
            "launcher_sha256": launcher_sha,
            "extension_sha256": sha256_file(extension),
        }
        if linux:
            runtime["platform"] = "linux-x64"
        if shader_runtime is not None:
            runtime["shader_runtime_manifest_sha256"] = sha256_file(folder / "shader-runtime" / "manifest.json")
        if movie_decoder is not None:
            runtime["movie_decoder_manifest_sha256"] = sha256_file(movie_decoder / movie_decoder_package.MANIFEST)
        if debug:
            runtime["configuration"] = "Debug"
            runtime["tools_sha256"] = tool_sha256
        (folder / "runtime.json").write_text(json.dumps(runtime, indent=2) + "\n", encoding="utf-8", newline="\n")
        reject_payload_leftovers(folder, frozenset(
            {f"project/bin/{extension_pdb.name}",
             *(f"tools/{Path(name).with_suffix('.pdb').name}" for name in tool_sha256)} if debug else ()))
        files = sorted(path for path in folder.rglob("*") if path.is_file())
        own_images = set(launcher_files) | reviewed_layer_art(folder)
        forbidden = [str(path.relative_to(folder)) for path in files
                     if (path.suffix.lower() in FORBIDDEN_PLAYER_SUFFIXES
                         and path.relative_to(folder).as_posix() not in own_images)
                     or path.name.casefold() == "starwarsg.exe"]
        if forbidden:
            raise ValueError(f"the player folder would carry game or generated files: {forbidden}")
        sums = "".join(f"{sha256_file(path)}  {path.relative_to(folder).as_posix()}\n" for path in files)
        (folder / PLAYER_SUMS).write_text(sums, encoding="utf-8", newline="\n")
        files.append(folder / PLAYER_SUMS)
        player_zip = out / f"{stem}-{variant}.zip"
        with zipfile.ZipFile(player_zip, "w", zipfile.ZIP_DEFLATED) as archive:
            for path in files:
                relative = path.relative_to(folder).as_posix()
                if not linux:
                    archive.write(path, f"{top}/{relative}")
                    continue
                # Explicit unix modes: the engine and play.sh run after a plain unzip, everything else is data.
                info = zipfile.ZipInfo.from_file(path, f"{top}/{relative}")
                info.compress_type = zipfile.ZIP_DEFLATED
                info.external_attr = (EXECUTABLE_MODE if relative in (player_godot, PLAYER_LAUNCHER_LINUX) else 0o644) << 16
                archive.writestr(info, path.read_bytes())
    return player_zip


MACOS_GODOT_SHA256 = "8bb66ecb051180aec755dcb4d80e9c82cf589d569fe43a2887924658b3f33208"
# The fork commit it was built from (tools/engine_pins.json): like the Linux engine, not rebuilt for the Windows pin's change.
MACOS_GODOT_FORK_COMMIT = "5b733a90f"


def require_code_signatures(libraries: list[Path]) -> None:
    """Apple Silicon loads no library without a valid signature; the linker's ad hoc one suffices for this app."""
    for library in libraries:
        check = subprocess.run(["codesign", "--verify", str(library)], capture_output=True, text=True, check=False)
        if check.returncode != 0:
            raise ValueError(f"{library.name} has no valid code signature: {(check.stdout + check.stderr).strip()}")


FAT_MAGIC = 0xCAFEBABE
CPU_TYPE_ARM64 = 0x0100000C


def write_arm64_engine(universal: Path, target: Path) -> None:
    """Write the arm64 part of the pinned universal engine: the bytes an Apple Silicon Mac runs, with the linker's signature.

    The Intel part has no signature at all, and macOS checks every part of a program inside an app, so one with it cannot
    verify. The app is for Apple Silicon only.
    """
    with universal.open("rb") as stream:
        magic, count = struct.unpack(">II", stream.read(8).ljust(8, b"\0"))
        if magic != FAT_MAGIC:
            raise ValueError(f"{universal.name} is not a universal program")
        parts = [struct.unpack(">5I", stream.read(20)) for _ in range(count)]
        arm64 = [(offset, size) for cpu, _, offset, size, _ in parts if cpu == CPU_TYPE_ARM64]
        if len(arm64) != 1:
            raise ValueError(f"{universal.name} has {len(arm64)} arm64 parts, not one")
        stream.seek(arm64[0][0])
        data = stream.read(arm64[0][1])
    if len(data) != arm64[0][1]:
        raise ValueError(f"{universal.name} is cut off")
    target.write_bytes(data)


def seal_macos_app(app: Path) -> None:
    """Give the finished app a bundle signature: ad hoc (no Apple identity, no cost), so macOS can name and check it as one app.

    Without --deep, which would sign the engine again: runtime.json records the engine's SHA-256. The seal covers every
    file of the app, so nothing may change in it afterwards.
    """
    for command in (["codesign", "--force", "--sign", "-", str(app)],
                    ["codesign", "--verify", "--deep", "--strict", "--verbose=2", str(app)]):
        result = subprocess.run(command, capture_output=True, text=True, check=False)
        if result.returncode != 0:
            raise RuntimeError(f"{' '.join(command[:-1])} failed on {app.name}: {(result.stdout + result.stderr).strip()}")


# A player's Mac has only these libraries: a Homebrew libc++, as the root test build links (docs/build.md), is not there.
MACOS_SYSTEM_LIBRARY_PREFIXES = ("/usr/lib/", "/System/Library/")
# LSMinimumSystemVersion of the app, and the deployment target its programs are built with.
MACOS_MINIMUM_VERSION = "14.0"
MACOS_PLAYER_README = ROOT / "tools/release/readme-macos-app.md"
MACOS_LOCAL_NETWORK_USAGE = "EAWR finds and connects to the other players' computers on your local network for LAN games."


def require_portable_macos_binaries(binaries: list[Path]) -> None:
    """Refuse a program or library that a player's Mac cannot load: not built for Apple Silicon, loading a library from
    outside the system, or needing a newer macOS than the app says."""
    def tool(*command: str) -> str:
        result = subprocess.run(list(command), capture_output=True, text=True, check=False)
        if result.returncode != 0:
            raise ValueError(f"{command[0]} failed on {Path(command[-1]).name}: {result.stderr.strip()}")
        return result.stdout

    def numbers(version: str) -> tuple[int, ...]:
        return tuple(int(part) for part in version.split("."))

    for binary in binaries:
        architectures = tool("lipo", "-archs", str(binary)).split()
        if "arm64" not in architectures:
            raise ValueError(f"{binary.name} is built for {' '.join(architectures) or 'nothing'}, not arm64")
        # The first line names the file; a library then lists its own install name among what it loads.
        linked = [line.split(" (compatibility")[0].strip() for line in tool("otool", "-L", str(binary)).splitlines()[1:]
                  if line.startswith(("\t", " "))]
        foreign = [name for name in linked if not name.startswith(MACOS_SYSTEM_LIBRARY_PREFIXES)
                   and name not in (f"@rpath/{binary.name}", f"@loader_path/{binary.name}")]
        if foreign:
            raise ValueError(f"{binary.name} loads {', '.join(foreign)}, which a player's Mac does not have: build it with "
                             "Apple's compiler (/usr/bin/clang), not Homebrew's")
        floors = re.findall(r"^\s*minos (\S+)$", tool("otool", "-l", str(binary)), re.MULTILINE)
        if not floors or any(numbers(floor) > numbers(MACOS_MINIMUM_VERSION) for floor in floors):
            raise ValueError(f"{binary.name} needs macOS {', '.join(floors) or 'unknown'}, newer than {MACOS_MINIMUM_VERSION}: "
                             f"build it with -DCMAKE_OSX_DEPLOYMENT_TARGET={MACOS_MINIMUM_VERSION}")


def package_macos_app(version: str, out: Path, godot: Path, expect_identity: Optional[str] = None,
                      launcher: Optional[Path] = None, mods_service: Optional[Path] = None,
                      manager_artifact: Optional[Path] = None, launcher_pin: Path = launcher_artifact.DEFAULT_PIN,
                      with_mods_manager: bool = False, movie_decoder: Optional[Path] = None,
                      revised_layer: Optional[Path] = None, allow_missing_revised_layer: bool = False,
                      public: bool = False) -> Path:
    """Build an Apple Silicon app, signed ad hoc only (no Apple Developer ID), around the pinned editor and the project.

    With launcher (the native macOS launcher, apps/launcher) the app starts through it: it finds or asks for the game, as on
    the other systems. Its kit folder is Contents/Resources: the project, runtime.json and, with_mods_manager, Revised
    Launcher (which the app then opens) and its programs. Without one a short script starts the engine on a fixed or EAWR_GAME_ROOT folder.
    With movie_decoder (needs the launcher, whose runtime.json records it) its libraries go beside the viewer's own in
    project/bin, its licences and source archive into Contents/Resources.
    revised_layer goes into Contents/Resources/Revised. public is the release download: it needs the launcher, the mods
    manager, the movie decoder and the reviewed layer, drops "-preview" from the name and holds one top folder (as the
    other release archives do: the signing tool requires it).

    This is a project runner, not an exported Godot template. The host must run the import
    and headless smoke before distributing it; GUI and game-data use require a tester.
    """
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]*", version):
        raise ValueError("invalid macOS app version")
    if sha256_file(godot) != MACOS_GODOT_SHA256:
        raise ValueError("macOS engine does not match the pinned universal editor")
    extension = VIEWER_PROJECT / "bin" / PLATFORMS["macos-arm64"]["extension"]
    if not extension.is_file():
        raise FileNotFoundError(f"macOS viewer extension not built: {extension}")
    if with_mods_manager and launcher is None:
        raise ValueError("the macOS mods manager needs the native launcher (--launcher)")
    if movie_decoder is not None:
        if launcher is None:
            raise ValueError("the macOS movie decoder is recorded in runtime.json, which only the app with the native launcher has (--launcher)")
        movie_decoder_package.verify(movie_decoder, "macos-arm64")
    if public and (launcher is None or not with_mods_manager or movie_decoder is None):
        raise ValueError("a public macOS app needs --launcher, --with-mods-manager and --movie-decoder")
    verify_identity(expect_identity, [(extension, True)])
    programs_built = [extension, launcher]
    if with_mods_manager:
        programs_built += [mods_service, mods_service and launcher_artifact.load_check_helper(mods_service)]
    require_portable_macos_binaries([path for path in programs_built if path is not None])
    verify_kit_label(release_label(version) if public else read_kit_label(), [(path, False) for path in programs_built if path is not None])
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="eawr-macos-") as temporary:
        if with_mods_manager:
            cache = Path(temporary) / "manager-cache"
            cache.mkdir()
            manager_artifact = launcher_artifact.prepare(mods_service, launcher, manager_artifact, launcher_pin, cache)
        app = Path(temporary) / "EAWR.app"
        macos = app / "Contents" / "MacOS"
        resources = app / "Contents" / "Resources"
        project = resources / "project"
        macos.mkdir(parents=True)
        project.mkdir(parents=True)
        for path in sorted(VIEWER_PROJECT.rglob("*")):
            relative = path.relative_to(VIEWER_PROJECT)
            if not path.is_file() or ".godot" in relative.parts:
                continue
            if relative.parts[0] == "bin" and path.name != extension.name:
                continue
            target = project / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, target)
        engine = macos / "godot"
        write_arm64_engine(godot, engine)
        engine.chmod(0o755)
        launch = macos / "EAWR"
        programs = {launch, engine}
        own_images: set[Path] = set()
        if launcher is not None:
            shutil.copyfile(launcher, launch)
            runtime = {"schema": "eawr-player-runtime/1", "variant": "player", "platform": "macos-arm64",
                       "godot_identity": pinned_runtime_identity(engine, MACOS_GODOT_FORK_COMMIT)[0],
                       "godot_sha256": sha256_file(engine),
                       # As the app's entry the launcher is signed with the app, whose seal covers this file: no hash can hold.
                       "launcher_sha256": sha256_file(launcher) if with_mods_manager else None,
                       "extension_sha256": sha256_file(extension)}
            if movie_decoder is not None:
                runtime["movie_decoder_manifest_sha256"] = sha256_file(movie_decoder / movie_decoder_package.MANIFEST)
            (resources / "runtime.json").write_text(json.dumps(runtime, indent=2) + "\n", encoding="utf-8", newline="\n")
        else:
            launch.write_text("""#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
project="$here/../Resources/project"
if [ "${EAWR_PREVIEW_SMOKE:-}" = 1 ]; then
  exec "$here/godot" --headless --path "$project" --editor --quit
fi
root=${EAWR_GAME_ROOT:-${EAWR_EAW_GAME_ROOT:-}}
if [ -z "$root" ]; then
  root="$HOME/Library/Application Support/Steam/steamapps/common/Star Wars Empire at War"
fi
exec "$here/godot" --path "$project" -- --eawr-game-root "$root" --eawr-front-end --eawr-launcher-start "$@"
""", encoding="utf-8", newline="\n")
        if with_mods_manager:
            launcher_artifact.install_manager(resources, mods_service, manager_artifact, launcher_pin)
            programs |= {resources / "eawr_mods_service", resources / "eawr_loadcheck"}
            own_images = {resources / name for name in pinned_launcher_files(manager_artifact)}
            # As the AppImage: the app opens Revised Launcher, and --play starts the game directly.
            start_script = macos / "start"
            start_script.write_text("""#!/bin/sh
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ "${1:-}" = --play ]; then shift; exec "$here/EAWR" "$@"; fi
exec "$here/EAWR" --mods "$@"
""", encoding="utf-8", newline="\n")
            programs.add(start_script)
        for program in programs:
            program.chmod(0o755)
        with (app / "Contents" / "Info.plist").open("wb") as stream:
            plistlib.dump({"CFBundleExecutable": "start" if with_mods_manager else "EAWR", "CFBundleIdentifier": "org.eawrevised.preview",
                            "CFBundleName": "EAWR", "CFBundlePackageType": "APPL",
                            "CFBundleShortVersionString": version.removeprefix("v"), "LSMinimumSystemVersion": MACOS_MINIMUM_VERSION,
                            # The entry may be a shell script, which names no architecture: without this macOS can ask for Rosetta.
                            "LSArchitecturePriority": ["arm64"],
                            # macOS 15 and newer ask before an app connects or broadcasts on the local network (LAN play);
                            # the question shows this text.
                            "NSLocalNetworkUsageDescription": MACOS_LOCAL_NETWORK_USAGE}, stream)
        for name in DOCS:
            shutil.copyfile(ROOT / name, resources / name)
        # The app ships the patched engine, so it carries the same pinned licences/ set as every other player.
        export_package.bundle_licenses(resources)
        readme = MACOS_PLAYER_README.read_text(encoding="utf-8")
        if (public or revised_layer is not None) and stage_revised_layer(resources, revised_layer, allow_missing_revised_layer, public):
            own_images |= {resources / name for name in reviewed_layer_art(resources)}
            readme += f"\n{REVISED_LAYER_README}\n"
        if movie_decoder is not None:
            # Beside the viewer's own library, the only folder it loads the movie decoder from.
            staged = movie_decoder_package.stage(movie_decoder, "macos-arm64", project / "bin", resources)
            require_code_signatures([path for path in staged if path.parent == project / "bin"])
            readme += f"\n{movie_decoder_package.credit()}\n"
        preimport_project(engine, project)
        smoke_env = dict(os.environ, EAWR_PREVIEW_SMOKE="1")
        start = [str(launch)] if launcher is None else [str(engine), "--headless", "--path", str(project), "--editor", "--quit"]
        smoke = subprocess.run(start, env=smoke_env, capture_output=True, text=True,
                               timeout=IMPORT_TIMEOUT_SECONDS, check=False)
        output = smoke.stdout + smoke.stderr
        if smoke.returncode != 0 or "ERROR:" in output:
            raise RuntimeError(f"macOS headless smoke failed (exit {smoke.returncode}): {output[-2000:]}")
        shutil.rmtree(project / ".godot" / "editor", ignore_errors=True)
        reject_payload_leftovers(app)
        forbidden = [p for p in app.rglob("*") if p.is_file() and p.suffix.lower() in FORBIDDEN_PLAYER_SUFFIXES
                     and p not in own_images]
        if forbidden:
            raise ValueError(f"macOS app contains forbidden payload: {forbidden[0].name}")
        seal_macos_app(app)
        stem = archive_stem(version, "macos-arm64")
        archive_path = out / (f"{stem}.zip" if public else f"{stem}-preview.zip")
        top = f"{stem}/" if public else ""
        with zipfile.ZipFile(archive_path, "w", zipfile.ZIP_DEFLATED) as archive:
            for path in sorted(app.rglob("*")):
                if path.is_file():
                    info = zipfile.ZipInfo.from_file(path, f"{top}EAWR.app/{path.relative_to(app).as_posix()}")
                    info.compress_type = zipfile.ZIP_DEFLATED
                    # With the file type: macOS's own unpacker drops the permissions of an entry without one.
                    info.external_attr = (stat.S_IFREG | (0o755 if path in programs else 0o644)) << 16
                    archive.writestr(info, path.read_bytes())
            # Beside the app, where a player sees it before the first start.
            archive.writestr(f"{top}README.md", readme.encode("utf-8"), zipfile.ZIP_DEFLATED)
    return archive_path


def package(build_dir: Path, platform: str, version: str, out: Path, godot: Optional[Path] = None,
            launcher: Optional[Path] = None,
            importer: Callable[[Path, Path], Optional[str]] = godot_import,
            mods_service: Optional[Path] = None, manager_artifact: Optional[Path] = None,
            launcher_pin: Path = launcher_artifact.DEFAULT_PIN, with_mods_manager: bool = False,
            expect_identity: Optional[str] = None, shader_runtime: Optional[Path] = None,
            revised_layer: Optional[Path] = None, allow_missing_revised_layer: bool = False,
            public: bool = False, readme_note: str = "", import_godot: Optional[Path] = None,
            linux_viewer: Optional[Path] = None, movie_decoder: Optional[Path] = None) -> list[Path]:
    if (VIEWER_PROJECT / "cross-build-rig-only.json").exists():
        raise ValueError("cross-built viewer artifacts are for rig runs only")
    spec = PLATFORMS[platform]
    if platform == "macos-arm64" and godot is not None:
        if any((shader_runtime, linux_viewer)):
            raise ValueError("the macOS app does not support shader runtime or Linux viewer options")
        # A release download's service and load check must name this build (check_release_builds reads them).
        programs = [mods_service, mods_service and launcher_artifact.load_check_helper(mods_service)]
        verify_identity(expect_identity, [(path, public) for path in programs if path is not None]
                        + ([(launcher, False)] if launcher is not None else []))
        return [package_macos_app(version, out, godot, expect_identity, launcher, mods_service, manager_artifact, launcher_pin,
                                  with_mods_manager, movie_decoder, revised_layer, allow_missing_revised_layer, public)]
    if linux_viewer is not None and platform != "linux-x64":
        raise ValueError("--linux-viewer is the Linux x64 viewer extension: it needs --platform linux-x64")
    install_viewer_extension(spec, linux_viewer, expect_identity)
    if shader_runtime is not None:
        if platform != "windows-x64":
            raise ValueError("shader runtime package is qualified for Windows x64 only")
        shader_runtime_package.verify(shader_runtime)
    if godot is not None:
        warn_missing_movie_decoder(public, movie_decoder)
    if movie_decoder is not None:
        if godot is None:
            raise ValueError("the movie decoder goes into the player folder (--godot)")
        movie_decoder_package.verify(movie_decoder, platform)
    if with_mods_manager and godot is None:
        raise ValueError("manager packaging needs the player folder (--godot)")
    if godot is not None and platform not in ("windows-x64", "linux-x64"):
        raise ValueError("the player folder is Windows x64 and Linux x64 only (arm64 and macOS are not shipped)")
    verify_identity(expect_identity, identity_binaries(spec, build_dir, "Release", launcher, mods_service))
    verify_kit_label(read_kit_label(), identity_binaries(spec, build_dir, "Release", launcher, mods_service))
    out.mkdir(parents=True, exist_ok=True)
    stem = archive_stem(version, platform)

    developer_zip = out / f"{stem}-developer.zip"
    with zipfile.ZipFile(developer_zip, "w", zipfile.ZIP_DEFLATED) as archive:
        for name in TOOLS:
            binary = find_tool(build_dir, name, spec["exe"])
            info = zipfile.ZipInfo.from_file(binary, f"{stem}-developer/bin/{binary.name}")
            info.external_attr = 0o755 << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            archive.writestr(info, binary.read_bytes())
        add_docs(archive, f"{stem}-developer", "readme-developer.md")

    extension = VIEWER_PROJECT / "bin" / spec["extension"]
    if not extension.is_file():
        raise FileNotFoundError(f"viewer extension not built: {extension}")
    files = [developer_zip]
    if godot is not None:
        files.append(build_player(stem, spec, out, godot, launcher, importer, mods_service=mods_service,
                                  manager_artifact=manager_artifact, launcher_pin=launcher_pin,
                                  with_mods_manager=with_mods_manager, shader_runtime=shader_runtime, revised_layer=revised_layer,
                                  allow_missing_revised_layer=allow_missing_revised_layer, public=public,
                                  readme_note=readme_note, import_godot=import_godot, movie_decoder=movie_decoder))
    return files


def package_debug(build_dir: Path, version: str, out: Path, godot: Path, launcher: Optional[Path],
                  importer: Callable[[Path, Path], Optional[str]] = godot_import,
                  mods_service: Optional[Path] = None, manager_artifact: Optional[Path] = None,
                  launcher_pin: Path = launcher_artifact.DEFAULT_PIN, with_mods_manager: bool = False,
                  expect_identity: Optional[str] = None, shader_runtime: Optional[Path] = None,
                  revised_layer: Optional[Path] = None, allow_missing_revised_layer: bool = False,
                  public: bool = False, readme_note: str = "", import_godot: Optional[Path] = None,
                  movie_decoder: Optional[Path] = None) -> Path:
    """The Windows x64 debug variant (eaw-revised-<version>-windows-x64-debug.zip).

    build_dir is the root build's Debug configuration; the viewer project's bin/ must hold the Debug extension
    and its PDB when this runs (build the Release archives first: both builds write to the same bin/).
    """
    spec = PLATFORMS["windows-x64"]
    verify_identity(expect_identity, identity_binaries(spec, build_dir, "Debug", launcher, mods_service))
    verify_kit_label(read_kit_label(), identity_binaries(spec, build_dir, "Debug", launcher, mods_service))
    warn_missing_movie_decoder(public, movie_decoder)
    if movie_decoder is not None:
        movie_decoder_package.verify(movie_decoder, "windows-x64")
    out.mkdir(parents=True, exist_ok=True)
    return build_player(archive_stem(version, "windows-x64"), spec, out, godot, launcher, importer, build_dir, mods_service, manager_artifact, launcher_pin, with_mods_manager, shader_runtime, revised_layer, allow_missing_revised_layer, public, readme_note, import_godot, movie_decoder)


# The Linux x64 player zip is the input of tools/release/linux_appimage.py and the Linux player gate, not a release
# download (owner 12-07: the AppImage is the Linux player). It is still written, but never listed in the checksums.
UNPUBLISHED_SUFFIXES = ("-linux-x64-player.zip",)


def write_sums(files: list[Path], out: Path) -> Path:
    sums = out / "SHA256SUMS.txt"
    lines = [f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.name}"
             for path in sorted(files) if not path.name.endswith(UNPUBLISHED_SUFFIXES)]
    sums.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    return sums


def retain_release_symbols(build_dir, version, store, debug=False):
    """Private archive is deliberately outside the public assets and sums list."""
    identity = symbol_store.build_identity(Path(build_dir) / "src/core/generated/build_identity.cpp")
    binaries = retained_binaries(build_dir, debug)
    return symbol_store.archive(store, identity, binaries,
                                "release-" + version + ("-Debug" if debug else "-Release"), release=True)


NO_SYMBOLS_NOTE = "symbols: none (test kit)"


def retained_binaries(build_dir, debug=False) -> list[Path]:
    """The PE images whose private symbols a release retains (the viewer extension and the headless tools)."""
    binaries = [VIEWER_PROJECT / "bin" / PLATFORMS["windows-x64"]["extension"]]
    binaries += [find_tool(build_dir, name, ".exe", "Debug" if debug else "Release") for name in TOOLS]
    return binaries


def check_symbol_identities(build_dir, debug=False) -> None:
    """Fail at the start, naming every retained PE without a PDB identity, a matching PDB beside it, or missing, not only the first."""
    problems = []
    names = [VIEWER_PROJECT / "bin" / PLATFORMS["windows-x64"]["extension"]]
    for name in TOOLS:
        try:
            names.append(find_tool(build_dir, name, ".exe", "Debug" if debug else "Release"))
        except FileNotFoundError as error:
            problems.append(f"{name}.exe: {error}")
    for binary in names:
        try:
            pdb_name, key, _ = symbol_store.pe_identity(binary.read_bytes())
        except FileNotFoundError:
            problems.append(f"{binary}: missing")
            continue
        except ValueError as error:
            problems.append(f"{binary}: {error}")
            continue
        symbols = binary.parent / pdb_name
        try:
            if symbol_store.inspect(symbols, symbol_store.pdb_identity) != key:
                problems.append(f"{binary}: {pdb_name} does not match the image")
        except FileNotFoundError:
            problems.append(f"{binary}: {pdb_name} is missing beside it")
        except (OSError, ValueError) as error:
            problems.append(f"{binary}: {pdb_name}: {error}")
    if problems:
        raise ValueError("these binaries cannot be retained with private symbols:\n  " + "\n  ".join(problems)
                         + "\nrebuild with --require-symbols (and --viewer), or pass --no-symbols for an owner test kit")


def git_head() -> str:
    result = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "HEAD"], capture_output=True, text=True, check=False)
    if result.returncode != 0:
        raise ValueError("cannot read the packaged commit from git: pass --expect-identity <commit>")
    return result.stdout.strip()


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build-dir", type=Path, help="the root CMake build (out/build/<preset>)")
    parser.add_argument("--platform", choices=sorted(PLATFORMS))
    parser.add_argument("--version")
    parser.add_argument("--out", type=Path, default=ROOT / "out" / "release")
    parser.add_argument("--symbol-store", type=Path,
                        default=Path(os.environ["EAWR_SYMBOL_STORE"]) if os.environ.get("EAWR_SYMBOL_STORE") else None,
                        help="private Windows symbol archive location (outside public release output); "
                             "defaults to $EAWR_SYMBOL_STORE, required for windows-x64")
    parser.add_argument("--godot", type=Path,
                        help="pinned standard Godot 4.7.2 Windows GUI executable: also write the player zip")
    parser.add_argument("--linux-import-godot", type=Path,
                        help="the pinned official Linux Godot editor (tools/release/godot_linux_import.py): on a Linux host it writes "
                             "the project's .godot metadata, and the shipped Windows exe is never run (no Wine)")
    parser.add_argument("--linux-viewer", type=Path,
                        help="the Linux x64 viewer extension (libeawr_viewer.linux.template_release.x86_64.so) built by the native "
                             "Linux viewer leg; --platform linux-x64 only")
    parser.add_argument("--launcher", type=Path, help="the launcher exe to place at the player folder's root as EAWR.exe")
    parser.add_argument("--expect-identity", metavar="SHA",
                        help="the full commit hash every shipped binary must embed as its build identity "
                             "(default: git HEAD of this checkout); packaging is refused on any other")
    parser.add_argument("--sums-only", action="store_true", help="only write SHA256SUMS.txt for the zips and AppImages in --out")
    parser.add_argument("--debug", action="store_true",
                        help="write only the Windows x64 debug archive: --build-dir is the root build's Debug "
                             "configuration, the viewer project's bin/ holds the Debug extension and its PDB "
                             "(needs --godot and --launcher); SHA256SUMS.txt is left to --sums-only")
    parser.add_argument("--mods-service", type=Path, help="pool-built static-CRT mods service")
    parser.add_argument("--launcher-artifact", type=Path, help="local pinned manager zip; otherwise GitHub release")
    parser.add_argument("--launcher-pin", type=Path, default=launcher_artifact.DEFAULT_PIN)
    parser.add_argument("--with-mods-manager", action="store_true", help="include the pinned manager and mods service")
    parser.add_argument("--shader-runtime", type=Path, help="offline verified shader DLL package")
    parser.add_argument("--movie-decoder", type=Path,
                        help="the movie decoder package of this platform (tools/ffmpeg_package/package.py --build) for the player folder "
                             "or the macOS app (with --launcher)")
    parser.add_argument("--revised-layer", type=Path, default=Path(os.environ["EAWR_REVISED_LAYER_DIR"]) if os.environ.get("EAWR_REVISED_LAYER_DIR") else None)
    parser.add_argument("--allow-missing-revised-layer", action="store_true", help="warn instead of failing for preview packages")
    parser.add_argument("--public", action="store_true", help="require the reviewed Revised layer and release symbols")
    parser.add_argument("--no-symbols", action="store_true",
                        help="owner TEST kit only: skip private symbol retention and note 'symbols: none (test kit)' in "
                             "the README and update manifest; refused with --public")
    parser.add_argument("--channel", choices=update_manifest.PUBLIC_CHANNELS,
                        help="update channel written to update-manifest.json (default: preview for a -suffix version, else stable)")
    parser.add_argument("--notes-file", type=Path,
                        help="release notes (the release body) written to the update manifest's notes, which the launcher shows")
    args = parser.parse_args(argv)
    sums = None
    note = NO_SYMBOLS_NOTE if args.no_symbols else ""
    manifest_notes = note
    if args.notes_file is not None:
        try:
            body = args.notes_file.read_text(encoding="utf-8").strip()
        except (OSError, UnicodeDecodeError) as error:
            print(f"package_release: cannot read --notes-file: {error}", file=sys.stderr)
            return 1
        manifest_notes = f"{note}\n\n{body}".strip() if note else body
    if args.movie_decoder is not None:
        manifest_notes = movie_decoder_package.with_credit(manifest_notes)
    try:
        with contextlib.ExitStack() as resources:
            if args.sums_only:
                files = sorted([*args.out.glob("*.zip"), *args.out.glob("*.AppImage")])
                if not files:
                    raise FileNotFoundError(f"no zips or AppImages in {args.out}")
            else:
                if not (args.build_dir and args.platform and args.version):
                    parser.error("--build-dir, --platform and --version are required")
                if args.no_symbols and args.public:
                    parser.error("--no-symbols is for owner test kits and cannot be combined with --public")
                if args.platform == "windows-x64" and not args.no_symbols:
                    check_symbol_identities(args.build_dir, args.debug)
                if args.expect_identity is None:
                    args.expect_identity = git_head()
                if args.with_mods_manager:
                    if not args.godot or args.platform not in ("windows-x64", "macos-arm64"):
                        parser.error("--with-mods-manager needs --godot and --platform windows-x64 or macos-arm64")
                    if not (args.launcher and args.mods_service):
                        parser.error("--with-mods-manager needs --launcher and --mods-service")
                    cache = Path(resources.enter_context(tempfile.TemporaryDirectory(prefix="eawr-manager-pin-")))
                    args.launcher_artifact = launcher_artifact.prepare(args.mods_service, args.launcher,
                        args.launcher_artifact, args.launcher_pin, cache)
                elif args.godot and not args.launcher and args.platform not in ("linux-x64", "macos-arm64"):
                    parser.error("--godot needs --launcher")
                if args.platform == "linux-x64" and (args.launcher or args.debug):
                    parser.error("the Linux x64 player has no launcher or debug variant (play.sh is built in)")
                if args.platform == "windows-x64":
                    if args.no_symbols:
                        print(f"package_release: {NO_SYMBOLS_NOTE}: private symbols are not retained", file=sys.stderr)
                    elif args.symbol_store is None:
                        parser.error("windows-x64 needs --symbol-store or the EAWR_SYMBOL_STORE environment variable")
                    if not args.no_symbols:
                        if args.symbol_store.resolve().is_relative_to(args.out.resolve()):
                            raise ValueError("private symbols must be outside the public release output")
                        retained = retain_release_symbols(args.build_dir, args.version, args.symbol_store, args.debug)
                        print(f"Private symbols retained: {retained}", file=sys.stderr)
                if args.debug:
                    if args.platform != "windows-x64" or not args.godot:
                        parser.error("--debug needs --platform windows-x64 and --godot")
                    files = [package_debug(args.build_dir, args.version, args.out, args.godot, args.launcher,
                                           mods_service=args.mods_service, manager_artifact=args.launcher_artifact,
                                           launcher_pin=args.launcher_pin, with_mods_manager=args.with_mods_manager,
                                           expect_identity=args.expect_identity, shader_runtime=args.shader_runtime, revised_layer=args.revised_layer,
                                           allow_missing_revised_layer=args.allow_missing_revised_layer, public=args.public,
                                           readme_note=note, import_godot=args.linux_import_godot, movie_decoder=args.movie_decoder)]
                else:
                    files = package(args.build_dir, args.platform, args.version, args.out, args.godot, args.launcher,
                                    mods_service=args.mods_service, manager_artifact=args.launcher_artifact,
                                    launcher_pin=args.launcher_pin, with_mods_manager=args.with_mods_manager,
                                    expect_identity=args.expect_identity, shader_runtime=args.shader_runtime, revised_layer=args.revised_layer,
                                    allow_missing_revised_layer=args.allow_missing_revised_layer, public=args.public,
                                    readme_note=note, import_godot=args.linux_import_godot,
                                    linux_viewer=args.linux_viewer, movie_decoder=args.movie_decoder)
            if not args.debug:
                if not args.sums_only:
                    player = next((f for f in files if f.name.endswith("-windows-x64-player.zip")), None)
                    if player is not None:
                        # The updater's manifest (docs/releasing.md): per-file and archive hashes of the zip just written.
                        print(update_manifest.write(player, args.out, args.version, args.expect_identity, args.channel, manifest_notes))
                    mac_app = next((f for f in files if f.name.endswith("-macos-arm64.zip")), None)
                    if mac_app is not None:
                        # Without notes the Mac launcher shows the release body.
                        print(update_manifest.write_macos(mac_app, args.out, args.version, args.expect_identity, args.channel))
                # The signing tool carries every listed file into the final folder.
                manifests = [args.out / name for name in (update_manifest.MANIFEST_NAME, update_manifest.MACOS_MANIFEST_NAME)]
                sums = write_sums(files + [path for path in manifests if path.is_file()], args.out)
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        print(f"package_release: {error}", file=sys.stderr)
        return 2
    for path in files + ([sums] if sums else []):
        print(path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
