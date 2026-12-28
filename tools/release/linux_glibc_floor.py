#!/usr/bin/env python3
"""Report and enforce the glibc floor of Linux ELF binaries (the Linux x64 player's viewer extension).

The floor is the highest GLIBC_x.y symbol version a binary imports (its version-needs table, the
same set `objdump -T` lists). Reading the table needs no binutils, so the checker runs on the build
host and in the unit tests alike. Also reported: the highest GLIBCXX_/CXXABI_/GCC_ versions (they
bind the binary to a libstdc++ / libgcc_s at least as new as the compiler that built it) and the
shared libraries it names (an allowlist keeps an accidental new runtime dependency out).

    linux_glibc_floor.py FILE... [--floor 2.38] [--max-glibcxx 3.4.32] [--allow-needed LIB]... [--json]

Exit 0 when every file is inside the limits, 1 when one is not (the offending versions are named),
2 for a file that is not a readable little-endian ELF64.
"""
from __future__ import annotations

import argparse
import json
import re
import struct
import sys
from pathlib import Path

PT_LOAD, PT_DYNAMIC = 1, 2
DT_NULL, DT_NEEDED, DT_STRTAB, DT_VERNEED, DT_VERNEEDNUM = 0, 1, 5, 0x6FFFFFFE, 0x6FFFFFFF
# The runtime libraries a Linux player extension may name; anything else is a new dependency.
DEFAULT_NEEDED = ("libc.so.6", "libm.so.6", "libstdc++.so.6", "libgcc_s.so.1", "ld-linux-x86-64.so.2")
FAMILIES = ("GLIBC", "GLIBCXX", "CXXABI", "GCC")
_VERSION = re.compile(r"^(GLIBC|GLIBCXX|CXXABI|GCC)_(\d+(?:\.\d+)*)$")


class ElfError(ValueError):
    """The file is not an ELF64 little-endian binary this checker can read."""


def version_key(text: str) -> tuple[int, ...]:
    return tuple(int(part) for part in text.split("."))


def _read_cstr(data: bytes, offset: int) -> str:
    if not 0 <= offset < len(data):
        raise ElfError("string offset outside the file")
    end = data.find(b"\0", offset)
    if end < 0:
        raise ElfError("unterminated string")
    return data[offset:end].decode("ascii", "replace")


def read_elf(data: bytes) -> dict:
    """{'needed': [lib, ...], 'versions': {family: [x.y, ...]}} of one ELF64 little-endian image."""
    if len(data) < 64 or data[:4] != b"\x7fELF":
        raise ElfError("not an ELF file")
    if data[4] != 2 or data[5] != 1:
        raise ElfError("only 64-bit little-endian ELF is supported")
    phoff, = struct.unpack_from("<Q", data, 0x20)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    loads, dynamic = [], None
    for index in range(phnum):
        base = phoff + index * phentsize
        if base + 56 > len(data):
            raise ElfError("program header table outside the file")
        p_type, _flags, p_offset, p_vaddr, _paddr, p_filesz, _memsz, _align = struct.unpack_from("<IIQQQQQQ", data, base)
        if p_type == PT_LOAD:
            loads.append((p_vaddr, p_offset, p_filesz))
        elif p_type == PT_DYNAMIC:
            dynamic = (p_offset, p_filesz)
    if dynamic is None:
        raise ElfError("no dynamic section (a static binary has no glibc floor to check)")

    def file_offset(vaddr: int) -> int:
        for start, offset, size in loads:
            if start <= vaddr < start + size:
                return offset + vaddr - start
        raise ElfError("virtual address outside every loaded segment")

    entries = {}
    needed_offsets = []
    offset, size = dynamic
    for position in range(offset, min(offset + size, len(data)) - 15, 16):
        tag, value = struct.unpack_from("<qQ", data, position)
        if tag == DT_NULL:
            break
        if tag == DT_NEEDED:
            needed_offsets.append(value)
        else:
            entries[tag] = value
    if DT_STRTAB not in entries:
        raise ElfError("no string table")
    strtab = file_offset(entries[DT_STRTAB])
    needed = [_read_cstr(data, strtab + value) for value in needed_offsets]
    versions: dict[str, set[str]] = {family: set() for family in FAMILIES}
    count = entries.get(DT_VERNEEDNUM, 0)
    if DT_VERNEED in entries and count:
        cursor = file_offset(entries[DT_VERNEED])
        for _ in range(count):
            if cursor + 16 > len(data):
                raise ElfError("version-needs table outside the file")
            _version, aux_count, _file, aux_offset, next_offset = struct.unpack_from("<HHIII", data, cursor)
            aux = cursor + aux_offset
            for _ in range(aux_count):
                if aux + 16 > len(data):
                    raise ElfError("version-needs table outside the file")
                _hash, _flags, _other, name, aux_next = struct.unpack_from("<IHHII", data, aux)
                match = _VERSION.match(_read_cstr(data, strtab + name))
                if match:
                    versions[match.group(1)].add(match.group(2))
                aux += aux_next
            if not next_offset:
                break
            cursor += next_offset
    return {"needed": needed,
            "versions": {family: sorted(found, key=version_key) for family, found in versions.items()}}


def inspect(path: Path) -> dict:
    """The glibc facts of a file: `needed`, per-family `versions`, and the highest of each as `glibc_max`, `glibcxx_max`."""
    try:
        info = read_elf(Path(path).read_bytes())
    except OSError as error:
        raise ElfError(f"cannot read {path}: {error}") from error
    top = {family: (info["versions"][family][-1] if info["versions"][family] else None) for family in FAMILIES}
    return {"needed": info["needed"], "versions": info["versions"], "glibc_max": top["GLIBC"],
            "glibcxx_max": top["GLIBCXX"], "cxxabi_max": top["CXXABI"], "gcc_max": top["GCC"]}


def check(info: dict, floor: str | None, max_glibcxx: str | None = None,
          allowed_needed: tuple[str, ...] = DEFAULT_NEEDED) -> list[str]:
    """Why `info` (from inspect) breaks the limits; an empty list when it does not.

    floor: no GLIBC_ version above it. max_glibcxx: no GLIBCXX_ version above it. A binary that imports no GLIBC_ symbol at all
    is refused when a floor is set: for a dynamic C++ extension that means the file was not read correctly."""
    problems = []
    if floor is not None:
        if info["glibc_max"] is None:
            problems.append("no GLIBC_ symbol versions found; the version table was not read")
        else:
            too_new = [v for v in info["versions"]["GLIBC"] if version_key(v) > version_key(floor)]
            if too_new:
                problems.append(f"needs glibc {too_new[-1]} (all above the floor {floor}: {', '.join(too_new)})")
    if max_glibcxx is not None and info["glibcxx_max"] is not None and version_key(info["glibcxx_max"]) > version_key(max_glibcxx):
        problems.append(f"needs GLIBCXX_{info['glibcxx_max']} (limit {max_glibcxx})")
    extra = [lib for lib in info["needed"] if lib not in allowed_needed]
    if extra:
        problems.append("names shared libraries outside the allowlist: " + ", ".join(extra))
    return problems


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("files", nargs="+", type=Path)
    parser.add_argument("--floor", metavar="X.Y", help="highest GLIBC_ version allowed")
    parser.add_argument("--max-glibcxx", metavar="X.Y.Z", help="highest GLIBCXX_ version allowed")
    parser.add_argument("--allow-needed", action="append", default=[], metavar="LIB", help="one more allowed shared library")
    parser.add_argument("--json", action="store_true", help="print one JSON object per file")
    args = parser.parse_args(argv)
    for value, name in ((args.floor, "--floor"), (args.max_glibcxx, "--max-glibcxx")):
        if value is not None and not re.fullmatch(r"\d+(\.\d+)+", value):
            parser.error(f"{name} must look like 2.38")
    allowed = DEFAULT_NEEDED + tuple(args.allow_needed)
    code = 0
    for path in args.files:
        try:
            info = inspect(path)
        except ElfError as error:
            print(f"glibc-floor: {path}: {error}", file=sys.stderr)
            return 2
        problems = check(info, args.floor, args.max_glibcxx, allowed)
        if args.json:
            print(json.dumps({"file": path.name, **info, "problems": problems}, sort_keys=True))
        else:
            print(f"glibc-floor: {path.name}: glibc {info['glibc_max']}, GLIBCXX {info['glibcxx_max']}, "
                  f"CXXABI {info['cxxabi_max']}, needs {' '.join(info['needed'])}")
        for problem in problems:
            print(f"glibc-floor: FAIL {path.name}: {problem}", file=sys.stderr)
        if problems:
            code = 1
    return code


if __name__ == "__main__":
    sys.exit(main())
