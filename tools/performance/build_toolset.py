#!/usr/bin/env python3
"""The compiler (toolset name and full version) of the two binaries of a matched before/after timing (#3681).

    python tools/performance/build_toolset.py show <file>
    python tools/performance/build_toolset.py pair --before <file> --after <file> [--receipt <timing receipt.json>]

<file> is a binary, or a JSON record: the provenance.json of a fetched sim_headless.exe, a viewer-artifact.json, or a
remake_bench results.json. `pair` prints both toolsets and whether they are the same, different or unknown; with --receipt
it also stores them as `toolsets` in that receipt. The exit code is 0 for all three verdicts: this informs, it is no gate.

A version comes only from the build or the binary, never from the machine that runs this. In order:
  1. the `toolset` a build wrote into its record (the cross build does), when the record's SHA-256 is this binary's;
  2. the compiler CMake recorded for the build tree the binary still lies in;
  3. the marks the compiler left in the binary: the Rich header of an .exe/.dll (MSVC), the .comment section of an ELF
     file (GCC, Clang). clang-cl leaves none, so its binaries need a record.
What none of them says is recorded as unknown, with the reason. Binaries and receipts from before this tool are read the
same way. MSVC is named by its toolset version (14.xx), which is the compiler version (19.xx) with another major number.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
import zipfile

SCHEMA = 1
VIEWER_DLL = "libeawr_viewer.windows.template_release.x86_64.dll"
# Rich header product ids of the 14.x tools.
RICH_LINKER = 0x0102
RICH_CXX = (0x0105, 0x0109)  # ordinary and link-time-code-generation C++ objects
RICH_UNMARKED = 0x0000


def unknown(reason: str) -> dict:
    return {"name": None, "version": None, "source": None, "reason": reason}


def known(name: str, version: str, source: str) -> dict:
    if name == "MSVC":
        # CMake reports the compiler (19.44.35211.0), a binary the toolset (14.44.35211): one form, so they compare.
        parts = version.split(".")
        version = ".".join(["14" if parts[0] == "19" else parts[0], *parts[1:3]])
    return {"name": name, "version": version, "source": source}


def is_known(toolset) -> bool:
    return isinstance(toolset, dict) and all(isinstance(toolset.get(k), str) and toolset[k] for k in ("name", "version"))


def label(toolset) -> str:
    return f"{toolset['name']} {toolset['version']}" if is_known(toolset) else "unknown"


def parse_banner(text: str) -> dict | None:
    """The toolset of a Clang --version line ("Ubuntu clang version 18.1.3 (1ubuntu1)"), or None."""
    match = re.search(r"\bclang version (\d+(?:\.\d+)+\S*)", text)
    return {"name": "Clang", "version": match.group(1)} if match else None


def read_job_toolset(job_dir: Path) -> dict:
    """{"toolset": {...}} from the toolset.log a cross build job wrote, {} for a job from before it."""
    try:
        toolset = parse_banner((Path(job_dir) / "toolset.log").read_text(encoding="utf-8", errors="replace"))
    except OSError:
        return {}
    return {"toolset": toolset} if toolset else {}


# --- marks in the binary -----------------------------------------------------------------------------------------------

def _rich_entries(data: bytes, pe: int) -> list[tuple[int, int, int]] | None:
    """(product id, build, object count) rows of the linker's Rich header, None without one."""
    end = data.rfind(b"Rich", 0x40, pe)
    if end < 0 or end + 8 > pe:
        return None
    key = struct.unpack_from("<I", data, end + 4)[0]
    words = []
    for offset in range(end - 4, 0x3C, -4):
        word = struct.unpack_from("<I", data, offset)[0] ^ key
        if word == 0x536E6144:  # "DanS"
            words = words[::-1][3:]  # three padding words follow the start mark
            return [(words[i] >> 16, words[i] & 0xFFFF, words[i + 1]) for i in range(0, len(words) - 1, 2)]
        words.append(word)
    return None


def _pe_toolset(data: bytes, msvc: bool) -> dict:
    """`msvc`: the build's record names an MSVC preset, so objects without a mark are not another compiler's."""
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        return unknown("not a Windows or ELF binary")
    rows = _rich_entries(data, pe)
    if rows is None:
        return unknown("the binary carries no compiler mark (clang-cl with lld-link leaves none) and has no build record")
    major, minor = data[pe + 26], data[pe + 27]
    linkers = {build for product, build, _ in rows if product == RICH_LINKER}
    compilers = {build for product, build, _ in rows if product in RICH_CXX}
    if major != 14 or len(linkers) != 1 or not linkers <= compilers:
        return unknown("the binary's Rich header does not name one MSVC toolset for the C++ objects and the linker")
    if not msvc and any(product == RICH_UNMARKED and count for product, _, count in rows):
        return unknown("some objects carry no MSVC mark, so another compiler (clang-cl) may have built them; needs a build record")
    return known("MSVC", f"{major}.{minor}.{linkers.pop():05d}", "binary")


def _elf_comment(data: bytes) -> list[str]:
    if data[4:6] != b"\x02\x01":  # 64-bit little endian, the only kind we build
        return []
    offset, = struct.unpack_from("<Q", data, 0x28)
    size, count, names = struct.unpack_from("<HHH", data, 0x3A)
    if not offset or names >= count:
        return []

    def section(index):
        name, _, _, _, start, length = struct.unpack_from("<IIQQQQ", data, offset + index * size)
        return name, start, length

    strings = section(names)[1]
    for index in range(count):
        name, start, length = section(index)
        begin = strings + name
        if data[begin:begin + 9] == b".comment\0":
            return [text.decode("utf-8", "replace") for text in data[start:start + length].split(b"\0") if text]
    return []


def _elf_toolset(data: bytes) -> dict:
    comments = _elf_comment(data)
    clang = {row["version"] for row in map(parse_banner, comments) if row}
    gcc = {match.group(1) for match in (re.match(r"GCC: \(.*\) (\d+(?:\.\d+)+)", text) for text in comments) if match}
    # A Clang binary also carries the GCC mark of the C runtime's start files; a GCC one carries no Clang mark.
    name, versions = ("Clang", clang) if clang else ("GNU", gcc)
    if len(versions) == 1:
        return known(name, versions.pop(), "binary")
    if versions:
        return unknown(f"objects of several {name} versions: {', '.join(sorted(versions))}")
    return unknown("the binary carries no compiler mark and has no build record")


def binary_toolset(data: bytes, msvc: bool = False) -> dict:
    try:
        if data[:4] == b"\x7fELF":
            return _elf_toolset(data)
        if data[:2] == b"MZ":
            return _pe_toolset(data, msvc)
    except (struct.error, IndexError):
        return unknown("the binary is truncated or damaged")
    return unknown("not a Windows or ELF binary")


# --- the build's record ------------------------------------------------------------------------------------------------

def _cmake_toolset(binary: Path) -> dict | None:
    """The compiler of the CMake build tree `binary` lies in; None outside one, or when the tree was set up after it."""
    tree = next((parent for parent in binary.resolve().parents if (parent / "CMakeCache.txt").is_file()), None)
    records = sorted(tree.glob("CMakeFiles/*/CMakeCXXCompiler.cmake"), key=lambda p: p.stat().st_mtime) if tree else []
    if not records or records[-1].stat().st_mtime > binary.stat().st_mtime:
        return None
    text = records[-1].read_text(encoding="utf-8", errors="replace")
    values = [re.search(rf'^set\(CMAKE_CXX_COMPILER_{key} "([^"]+)"\)', text, re.M) for key in ("ID", "VERSION")]
    return known(values[0].group(1), values[1].group(1), "build tree") if all(values) else None


def _load(path: Path) -> dict:
    record = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(record, dict):
        raise ValueError(f"{path.name} is no build record")
    return record


def _binary_with_record(path: Path, record: dict) -> dict:
    data = path.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    ignored = ""
    msvc = False
    if record:
        if str(record.get("dllSha256") or record.get("sha256") or "").lower() != digest:
            ignored = "; the build record beside it is for another file"
        elif is_known(record.get("toolset")):
            toolset = record["toolset"]
            return {**known(toolset["name"], toolset["version"], "build record"), "sha256": digest}
        else:
            preset = str(record.get("preset") or "")
            msvc = "msvc" in preset
    found = _cmake_toolset(path) or binary_toolset(data, msvc)
    if not is_known(found):
        found["reason"] += ignored
    return {**found, "sha256": digest}


def record_toolset(record: dict) -> dict:
    """The toolset a viewer artifact manifest names, else the marks of the DLL in its local zip."""
    digest = str(record.get("dllSha256") or record.get("sha256") or "").lower()
    if is_known(record.get("toolset")):
        found = known(record["toolset"]["name"], record["toolset"]["version"], "build record")
    else:
        found = unknown("the build record names no toolset")
        archive = Path(str(record.get("localZip") or ""))
        if digest and archive.is_file():
            try:
                with zipfile.ZipFile(archive) as zipped:
                    for name in zipped.namelist():
                        if name.replace("\\", "/").endswith(VIEWER_DLL):
                            data = zipped.read(name)
                            if hashlib.sha256(data).hexdigest() == digest:
                                found = binary_toolset(data)
            except (OSError, zipfile.BadZipFile):
                pass
    return {**found, "sha256": digest or None}


def read(path: Path | str, record: Path | str | None = None) -> dict:
    """The toolset of a binary, or of the binary a JSON record describes. `record`: the build record of the binary
    (default: provenance.json beside a sim_headless.exe)."""
    path = Path(path)
    if path.suffix == ".json":
        document = _load(path)
        if "scenes" in document and isinstance(document.get("meta"), dict):  # a remake_bench results.json
            meta = document["meta"]
            toolset = meta.get("viewer_toolset")
            if not is_known(toolset):
                toolset = unknown("the results name no toolset")
            return {**toolset, "sha256": meta.get("viewer_dll_sha256")}
        program = path.with_name("sim_headless.exe")
        if path.name == "provenance.json" and program.is_file():
            return _binary_with_record(program, document)
        return record_toolset(document)
    if record is None and path.name == "sim_headless.exe" and path.with_name("provenance.json").is_file():
        record = path.with_name("provenance.json")
    return _binary_with_record(path, _load(Path(record)) if record else {})


# --- the pair ----------------------------------------------------------------------------------------------------------

def compare(before: dict | None, after: dict | None) -> dict:
    """The `toolsets` block of a matched-pair receipt."""
    sides = {"before": before or unknown("not recorded"), "after": after or unknown("not recorded")}
    missing = [side for side, toolset in sides.items() if not is_known(toolset)]
    if missing:
        verdict = "unknown"
        note = (f"TOOLSET UNKNOWN for {' and '.join(missing)} (before {label(before)}, after {label(after)}): a difference "
                "between the compilers is not excluded as a cause of the timing difference")
    elif label(before) != label(after):
        verdict = "different"
        note = (f"TOOLSETS DIFFER (before {label(before)}, after {label(after)}): the compiler may cause part of the timing "
                "difference")
    else:
        verdict = "same"
        note = f"same toolset for both binaries: {label(before)}"
    return {"schemaVersion": SCHEMA, "verdict": verdict, "note": note, **sides}


def receipt_toolsets(receipt) -> dict:
    """The `toolsets` block of a timing receipt; one from before this tool reads as unknown."""
    block = receipt.get("toolsets") if isinstance(receipt, dict) else None
    return compare(block.get("before"), block.get("after")) if isinstance(block, dict) else compare(None, None)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    show = commands.add_parser("show", help="print the toolset of one binary or build record")
    show.add_argument("file", type=Path)
    pair = commands.add_parser("pair", help="compare the toolsets of the two binaries of a timing")
    pair.add_argument("--before", type=Path, required=True)
    pair.add_argument("--after", type=Path, required=True)
    pair.add_argument("--receipt", type=Path, help="timing receipt (a JSON object) that gets the result as `toolsets`")
    args = parser.parse_args(argv)
    try:
        if args.command == "show":
            print(json.dumps(read(args.file), indent=2))
            return 0
        result = compare(read(args.before), read(args.after))
        if args.receipt:
            receipt = _load(args.receipt)
            receipt["toolsets"] = result
            args.receipt.write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
        print(json.dumps(result, indent=2))
        print(result["note"], file=sys.stderr)
    except (OSError, ValueError) as error:
        print(f"build-toolset: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
