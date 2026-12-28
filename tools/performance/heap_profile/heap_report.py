#!/usr/bin/env python3
"""Turn eawr_heapprof dumps (legacy #3858) into tables of live heap bytes per owner, size class and allocation site.

    python -I heap_report.py DUMP [--base EARLIER_DUMP] --images DIR [--images DIR ...] [--out report.md] [--sites 40]

--images holds the profiled modules with their PDBs (matched by file name). --base subtracts an earlier dump of the
same run, giving what was added between the two (for example load mark stage3 -> stage4). Windows only (DbgHelp).
"""
import argparse
import collections
import ctypes
import ctypes.wintypes as wintypes
import os
import re
import sys

MIB = 1024 * 1024
# The first rule that matches any frame's "module!function" (leaf first) names the owner.
OWNERS = (
    ("audio", r"audio|sound|speech|music|wav|mp3"),
    ("lua", r"lua|sandbox|script::|::script"),
    ("xml and definition tables", r"xml|data::|unit_tables|UnitTables|catalog|registry"),
    ("textures", r"texture|dds|image"),
    ("models, meshes, animation", r"model|mesh|skeleton|skin|anim|clip|alamo|assets::"),
    ("collision and combat tables", r"collision|bvh|CombatTable|combat_table"),
    ("fog", r"fog"),
    ("particles and effects", r"particle|effect|emitter"),
    ("sim state", r"eawr::sim|TacticalSession|SessionStore|eawr::skirmish|eawr::battle"),
    ("virtual file system, archives", r"vfs|meg|archive|inflate"),
    ("HUD and interface", r"hud|ui::|font"),
    ("render scene and population", r"Population|populate|render|LiveSession|scene"),
    ("graphics driver", r"^(nv|amd|ati|ig|vulkan|dxgi|d3d|libGLES)[^!]*!"),
    ("godot engine", r"^godot"),
)
PLUMBING = re.compile(
    r"eawr_heapprof!|^ntdll!|^kernel(32|base)!|^ucrtbase!|!(std::|operator new|operator delete|_?malloc|_?calloc|"
    r"_?realloc|_?aligned_|_?recalloc|__std|_?expand|_Allocate|strdup|_strdup)|!.*::allocate$")


class Symbols:
    """DbgHelp over the dump's modules, expanding inlined frames."""

    class Info(ctypes.Structure):
        _fields_ = [("SizeOfStruct", wintypes.ULONG), ("TypeIndex", wintypes.ULONG), ("Reserved", ctypes.c_uint64 * 2),
                    ("Index", wintypes.ULONG), ("Size", wintypes.ULONG), ("ModBase", ctypes.c_uint64),
                    ("Flags", wintypes.ULONG), ("Value", ctypes.c_uint64), ("Address", ctypes.c_uint64),
                    ("Register", wintypes.ULONG), ("Scope", wintypes.ULONG), ("Tag", wintypes.ULONG),
                    ("NameLen", wintypes.ULONG), ("MaxNameLen", wintypes.ULONG), ("Name", ctypes.c_char * 2048)]

    def __init__(self, modules, directories):
        self.dbg = ctypes.WinDLL("dbghelp.dll")
        handle, u64, dword = ctypes.c_void_p, ctypes.c_uint64, wintypes.DWORD
        self.dbg.SymInitialize.argtypes = [handle, ctypes.c_char_p, wintypes.BOOL]
        self.dbg.SymLoadModuleEx.argtypes = [handle, handle, ctypes.c_char_p, ctypes.c_char_p, u64, dword, handle, dword]
        self.dbg.SymLoadModuleEx.restype = u64
        self.dbg.SymFromAddr.argtypes = [handle, u64, ctypes.POINTER(u64), handle]
        self.dbg.SymAddrIncludeInlineTrace.argtypes = [handle, u64]
        self.dbg.SymAddrIncludeInlineTrace.restype = dword
        self.dbg.SymQueryInlineTrace.argtypes = [handle, u64, dword, u64, u64, ctypes.POINTER(dword), ctypes.POINTER(dword)]
        self.dbg.SymFromInlineContext.argtypes = [handle, u64, wintypes.ULONG, ctypes.POINTER(u64), handle]
        self.dbg.SymSetOptions(0x2 | 0x4 | 0x200)  # UNDNAME | DEFERRED_LOADS | FAIL_CRITICAL_ERRORS
        self.process = ctypes.c_void_p(1)
        self.dbg.SymInitialize(self.process, ";".join(directories).encode(), False)
        self.modules = sorted(modules)
        self.cache = {}
        self.missing = []
        for base, size, path in self.modules:
            name = os.path.basename(path.replace("\\", "/"))
            local = next((os.path.join(d, name) for d in directories if os.path.exists(os.path.join(d, name))), None)
            if local:
                self.dbg.SymLoadModuleEx(self.process, None, local.encode(), None, base, size, None, 0)
            else:
                self.missing.append(name)

    def frames(self, address):
        """'module!function' names of one return address, innermost inlined function first."""
        if address in self.cache:
            return self.cache[address]
        module = next((m for m in self.modules if m[0] <= address < m[0] + m[1]), None)
        short = os.path.basename(module[2].replace("\\", "/")).rsplit(".", 1)[0] if module else "?"
        if short.startswith("libeawr_viewer"):
            short = "viewer"
        elif short.lower().startswith("godot"):
            short = "godot"
        lookup = address - 1  # the call, not the instruction after it
        info = self.Info()
        info.SizeOfStruct, info.MaxNameLen = 88, 2047
        displacement = ctypes.c_uint64()
        names = []
        count = self.dbg.SymAddrIncludeInlineTrace(self.process, lookup) if module else 0
        if count:
            context, frame = wintypes.DWORD(), wintypes.DWORD()
            if self.dbg.SymQueryInlineTrace(self.process, lookup, 0, lookup, lookup, ctypes.byref(context), ctypes.byref(frame)):
                for index in range(count):
                    if self.dbg.SymFromInlineContext(self.process, lookup, context.value + index,
                                                     ctypes.byref(displacement), ctypes.byref(info)):
                        names.append(info.Name.decode(errors="replace"))
        if module and self.dbg.SymFromAddr(self.process, lookup, ctypes.byref(displacement), ctypes.byref(info)) \
                and displacement.value < 0x20000:
            names.append(info.Name.decode(errors="replace"))
        if not names:
            names = ["+0x%x" % (address - module[0])] if module else ["?%x" % address]
        result = tuple(f"{short}!{name}" for name in names)
        self.cache[address] = result
        return result


def read_dump(path):
    totals, modules, stacks = {}, [], {}
    with open(path, encoding="utf-8", errors="replace") as stream:
        if not stream.readline().startswith("eawr-heapprof 1"):
            raise SystemExit(f"{path}: not an eawr-heapprof dump")
        complete = False
        for line in stream:
            parts = line.split()
            if not parts:
                continue
            if parts[0] == "T":
                totals[parts[1]] = int(parts[2])
            elif parts[0] == "M":
                modules.append((int(parts[1], 16), int(parts[2], 16), line.split(" ", 3)[3].rstrip("\n")))
            elif parts[0] == "S":
                key = (int(parts[1]), int(parts[2]), tuple(int(a, 16) for a in parts[7:]))
                previous = stacks.get(key, (0, 0, 0, 0))
                stacks[key] = tuple(a + int(b) for a, b in zip(previous, parts[3:7]))
            elif parts[0] == "END":
                complete = True
    if not complete:
        raise SystemExit(f"{path}: truncated dump")
    return totals, modules, stacks


def subtract(stacks, base):
    result = {}
    for key in set(stacks) | set(base):
        difference = tuple(a - b for a, b in zip(stacks.get(key, (0,) * 4), base.get(key, (0,) * 4)))
        if any(difference):
            result[key] = difference
    return result


def shorten(name, limit=150):
    for long, short in (("std::basic_string<char,std::char_traits<char>,std::allocator<char> >", "std::string"),
                        ("__cdecl ", ""), ("class ", ""), ("struct ", "")):
        name = name.replace(long, short)
    name = re.sub(r",std::(allocator|less|hash|equal_to|default_delete)<(?:[^<>]|<(?:[^<>]|<[^<>]*>)*>)*>", "", name)
    name = name.replace("|", "/")
    return name if len(name) <= limit else name[:limit - 1] + "…"


def classify(names):
    """(owner, allocation site, container/type) of one symbolized stack, leaf first."""
    site_index = next((i for i, n in enumerate(names) if not PLUMBING.search(n)), len(names) - 1)
    site = names[site_index] if names else "?"
    caller = next((n for n in names[site_index + 1:] if not PLUMBING.search(n)), "")
    # The innermost container or make_ frame above the site names the allocated type.
    kind = next((n.split("!", 1)[1] for n in reversed(names[:site_index])
                 if re.search(r"std::.*<|make_(unique|shared)", n.split("!", 1)[1])), "")
    owner = "other"
    for label, pattern in OWNERS:
        rule = re.compile(pattern, re.IGNORECASE)
        # Own frames decide first, innermost first; engine and driver only when no own frame matched.
        if label in ("graphics driver", "godot engine"):
            if any(rule.search(n) for n in names) and not any(n.startswith("viewer!") for n in names):
                owner = label
                break
        elif any(rule.search(n.split("!", 1)[1]) for n in (site, caller) if n.startswith("viewer!")):
            owner = label
            break
    if owner == "other":
        for label, pattern in OWNERS[:-2]:
            if any(n.startswith("viewer!") and re.search(pattern, n.split("!", 1)[1], re.IGNORECASE) for n in names):
                owner = label
                break
    return owner, site, caller, kind


CLASSES = ((0, 6, "< 64 B"), (6, 7, "64-127 B"), (7, 12, "128 B - 4 KiB"), (12, 17, "4 - 128 KiB"),
           (17, 20, "128 KiB - 1 MiB"), (20, 64, ">= 1 MiB"))


def class_name(size_class):
    return next(label for low, high, label in CLASSES if low <= size_class < high)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("dump")
    parser.add_argument("--base")
    parser.add_argument("--images", action="append", default=[])
    parser.add_argument("--out")
    parser.add_argument("--sites", type=int, default=40)
    args = parser.parse_args()
    totals, modules, stacks = read_dump(args.dump)
    base_totals = {}
    if args.base:
        base_totals, _, base = read_dump(args.base)
        stacks = subtract(stacks, base)
    symbols = Symbols(modules, args.images)

    owners = collections.Counter()
    owner_count = collections.Counter()
    classes = collections.Counter()
    class_count = collections.Counter()
    sites = collections.defaultdict(lambda: [0, 0, 0, collections.Counter()])
    virtual = collections.Counter()
    for (kind, size_class, addresses), (live, count, _total, total_count) in stacks.items():
        names = [name for address in addresses for name in symbols.frames(address)]
        owner, site, caller, container = classify(names)
        if kind == 1:
            virtual[(owner, shorten(site), shorten(caller))] += live
            continue
        owners[owner] += live
        owner_count[owner] += count
        classes[class_name(size_class)] += live
        class_count[class_name(size_class)] += count
        row = sites[(class_name(size_class), owner, shorten(site), shorten(caller), shorten(container, 120))]
        row[0] += live
        row[1] += count
        row[2] += total_count

    lines = [f"# Heap profile: {os.path.basename(args.dump)}"
             + (f" minus {os.path.basename(args.base)}" if args.base else ""), ""]
    for name in ("private_bytes", "working_set", "profiler_bytes"):
        value = totals.get(name, 0) - base_totals.get(name, 0)
        lines.append(f"- {name}: {value / MIB:,.0f} MiB")
    lines.append(f"- live heap requested by tracked blocks: {sum(owners.values()) / MIB:,.0f} MiB in {sum(owner_count.values()):,} blocks"
                 f" (dropped {totals.get('dropped', 0)}, frees of untracked blocks {totals.get('untracked_frees', 0)})")
    lines.append(f"- direct VirtualAlloc commits: {sum(virtual.values()) / MIB:,.0f} MiB")
    if symbols.missing:
        lines.append(f"- modules without a local image (frames shown as offsets): {', '.join(sorted(set(symbols.missing))[:20])}")

    def table(title, header, rows):
        lines.extend(["", f"## {title}", "", "| " + " | ".join(header) + " |", "|" + "---|" * len(header)])
        lines.extend("| " + " | ".join(str(cell) for cell in row) + " |" for row in rows)

    table("By owner", ("owner", "MiB", "blocks"),
          [(o, f"{b / MIB:,.1f}", f"{owner_count[o]:,}") for o, b in owners.most_common()])
    table("By block size", ("block size", "MiB", "blocks"),
          [(label, f"{classes[label] / MIB:,.1f}", f"{class_count[label]:,}") for _, _, label in CLASSES if classes[label]])

    def site_rows(selected, limit):
        ordered = sorted(selected, key=lambda item: -item[1][0])[:limit]
        return [(f"{live / MIB:,.1f}", f"{count:,}", f"{live // count if count else 0:,}", f"{total_count:,}", owner, site, caller, container)
                for (_, owner, site, caller, container), (live, count, total_count, _) in ordered]

    header = ("MiB", "blocks", "avg B", "allocs ever", "owner", "site", "called from", "type / container")
    merged = collections.defaultdict(lambda: [0, 0, 0, None])
    for (_, owner, site, caller, container), row in sites.items():
        target = merged[("", owner, site, caller, container)]
        for index in range(3):
            target[index] += row[index]
    table(f"Top {args.sites} allocation sites", header, site_rows(merged.items(), args.sites))
    for label in ("4 - 128 KiB", "< 64 B", "64-127 B"):
        table(f"Top {args.sites} sites of {label} blocks", header,
              site_rows([item for item in sites.items() if item[0][0] == label], args.sites))
    table("Top direct VirtualAlloc sites", ("MiB", "owner", "site", "called from"),
          [(f"{b / MIB:,.1f}", *key) for key, b in virtual.most_common(20)])
    text = "\n".join(lines) + "\n"
    if args.out:
        with open(args.out, "w", encoding="utf-8", newline="\n") as stream:
            stream.write(text)
    else:
        sys.stdout.write(text)


if __name__ == "__main__":
    main()
