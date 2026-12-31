# Virtual file system contract

The virtual file system supplies the only runtime path from a logical game/mod asset name to bytes. Callers
do not receive native paths and must not open a game or mod file directly. The public API is
`include/eawr/vfs/vfs.hpp`; the scanner is `asset_scan`.

## Logical paths and records

`canonicalize` converts `\\` to `/`, removes empty and `.` components, resolves internal
`..`, rejects traversal above the mount, and rejects absolute and drive-qualified paths.
Only ASCII `A`–`Z` is folded. Bytes outside ASCII are preserved exactly, so behavior does
not depend on the process locale and two differently cased non-ASCII names remain distinct.

`AssetRecord` exposes the canonical path, original spelling, layer ID, loose/archive origin,
byte size and stable source ID. It deliberately exposes no native path. The operations are:

- `Vfs::mount(ordered_layers)`: mount layers given highest root first (order below).
- `open(path)`: return bounded bytes for the winner.
- `stat(path)`: return the winner's provenance.
- `enumerate(prefix, extension)`: return effective winners sorted by canonical path.
- `enumerate_raw(prefix, extension)`: return all raw records for inventory work.
- `candidates(path)`: return winner then shadowed records in precedence order.
- `resolve_manifest_mount(layer, data_root)`: create an evidence-bounded active archive list.
- `probe_meg_archive(path, source_id)`: validate one MEG independently of active mounting.

Enumeration and lookup share the same canonical keys. Same-layer loose files that collapse
to one key are a deterministic mount failure, which prevents host directory enumeration
order from selecting a winner on Linux. Archive duplicate keys are also rejected.

## Precedence and its evidence

Roots are given highest first. For the standard profiles they are:

1. each `MODPATH` in command-line order (leaf mod first, dependencies after it);
2. Forces of Corruption expansion;
3. Empire at War base.

The *current game* is every root above except the base game when an expansion is mounted;
the base game is then its fallback. `resolve_manifest_chain` turns the roots into one search
order, strongest first (rules ML-04 to ML-09 and ML-48 in the
[mod-loading walk](behaviour/walks/mod-loading.md)):

1. loose files of the current roots, in root order;
2. the current game's archives;
3. the base game's archives;
4. the base game's loose files.

The current game's archives are one list in which a later entry wins:

- the entries of **one** `Data/MegaFiles.xml`, in document order: the first current root that
  has one. Later roots' manifests are not read;
- then `Patch.meg`, `Patch2.meg` and `64Patch.meg`. These three rank here even when the manifest
  also lists them; any other name listed twice keeps its first place;
- then the audio archives under `Data/Audio/SFX/` (their entries are mounted under
  `data/audio/sfx`).

Each of these names is mounted once, from the first current root that holds a file of that
name; a mod's file takes the game's place, and the game's copy is then not mounted at all.
Two consequences matter for mods:

- A mod's archives never beat the game's `64Patch.meg` (the text scripts) by being the mod's:
  they rank by their name's place in the list. A mod replaces that archive by shipping a
  `64Patch.meg` of its own.
- A game archive that the winning manifest does not list is not mounted, and an archive a
  mod ships under a name nothing lists is not mounted either. A mod without a manifest still
  has an archive mounted when it uses a listed name or a patch slot.

Evidence: debug-build reads of the lookup and registration order (EML-02, EML-04 to EML-06,
EML-21), and runs of the debug build with two synthetic mods (legacy EAWR-10255): a mod's
manifest archive, `Patch.meg` and `Patch2.meg` against the game's `64Patch.meg`; a loose mod
file against both; an XML file from a mod's manifest archive against the game's `Patch2.meg`
and `Config.meg`; a mod's own `64Patch.meg`; and a manifest-less mod's archive under a listed
name. A further run chained two synthetic mods: the parent's loose file beat the leaf's
manifest archive, the leaf's loose file and its copy of a same-named archive beat the parent's,
an archive only the parent's manifest lists was not mounted, and the parent supplied a listed
name and a `Patch.meg` the leaf did not have. Not covered by those runs, and resting on the
reads alone: a game loose file against a mod archive, and base-game loose files coming last.

A further batch read which archives the running game held open, with the installed mods and
copies of their patch files. The set matched this order for each: a mod's small placeholder
`Patch.meg`, `Patch2.meg` or `64Patch.meg` takes the slot like any archive, so the game's copy is
not mounted; a lower-case file name does too; one under `Data/Megs/` that no manifest lists is
not mounted at all; and where two mods of a chain ship the same slot, only the leaf's is.

So in a mod chain, a loose file in any mod beats every archive of every mod: a leaf that packs
a script into its archive loses to a parent that ships the same script loose.

### A 2007 installation with Steam's patch archives

The disc and GOG editions have no `Patch2.meg` and no `64Patch.meg`. A player who also owns the game on Steam can let the
2007 installation use Steam's: `use_steam_patches` takes the two `Data` folders of their Steam installation.

| ID | Rule | Evidence |
|---|---|---|
| SPA-01 | A base or expansion folder without `Patch2.meg` or `64Patch.meg` is mounted with the archive of that name from the Steam folder of the same game, at the slot's usual place. Its own archive, when it has one, is kept. | comparison of the files: without these four archives a Steam installation and the disc hold the same data |
| SPA-02 | Nothing else of the Steam folder is mounted, and nothing is copied or written. | project choice |
| SPA-03 | A Steam folder that lacks one of the four archives is refused. | project choice: a part of them matches neither edition |

`sim_headless` takes the Steam folder as `--steam-patches <game root>` in every mode.

A mod's archive of that name still takes the slot first. The layer and source names are the same as on Steam, so content
hashes are the same too.

### The files every edition has

Two players can only play together with the same game data. `use_shared_files` makes a Steam installation mount what the
disc and GOG editions have as well.

| ID | Rule | Evidence |
|---|---|---|
| SHF-01 | The base and expansion folders are mounted without their `Patch2.meg` and `64Patch.meg`. A mod's archives of those names stay. Nothing is written. | comparison of the files: without these four archives a Steam installation and the disc hold the same data |
| SHF-02 | Under a mod, when no mounted folder has a `64Patch.meg`, the scripts (`Data/Scripts`) of the expansion's `Config.meg` are mounted at that slot's place. | comparison of the files: `64Patch.meg` holds the source text of scripts that the same game's `Config.meg` has compiled. At its place the game's script wins over a mod's archive on Steam; this keeps the same winner without it. It depends only on the folders, not on the edition |
| SHF-03 | It is never combined with `use_steam_patches`: one leaves out what the other adds. | project choice |
| SHF-04 | When a LAN match is refused because a match identity part made from the game data differs (anything but the build), the message adds: "If one player has the disc or GOG version, the player with the Steam version chooses \"Play with disc and GOG players\" in Revised Launcher." | project choice; LAN test with the Steam files as installed against the shared files refused with "match identity mismatch: ai-data" (12-14) |

`sim_headless` takes `--shared-files` in every mode.

`resolve_manifest_mount` reads one folder by itself: its manifest entries that exist, the
audio names and the patch slots. It never glob-mounts all MEGs and never alphabetically
invents precedence. An absent declared archive is reported, not fabricated. Archive probing
is separate and does discover every `*.meg`.

A mod root without `Data/MegaFiles.xml` logs `EAWR-VFS-0012` when its manifest is looked for
(ML-09). Base and expansion roots still require a manifest.

`Vfs::mount` also takes hand-made layers (`SearchOrder::layer`): each is searched at its
place in the list, loose files first, then its archives from the last listed. Tools and
private caches use this; the game's layers come from `resolve_manifest_chain`.

`MegaFiles.xml` is parsed as XML, not searched as raw text. The document must be
well-formed, contain exactly one document element, and have a `Mega_Files` root; only its
direct, case-sensitive `File` children are declarations. Comments, processing instructions,
and nested `File` elements do not activate archives. Text and CDATA content are combined,
XML character/entity references are decoded, and a `File` containing child elements or no
text is rejected with `EAWR-VFS-0010`. Input is bounded to 4 MiB. pugixml auto-detects
supported Unicode XML
encodings (UTF-8 and BOM/declaration-signalled UTF-16/UTF-32). UTF-8/16/32 sequences are
validated after detection, and a declared encoding must match the detected Unicode family;
legacy encodings, mismatches, and malformed byte sequences fail as invalid manifests.
Document type declarations are rejected, and the parser performs no external entity
resolution or network access.

The parser dependency is pugixml 1.15, vendored from the pinned upstream release under
`third_party/pugixml/`. CMake builds that unmodified source locally as
`pugixml::pugixml`; configuring and building the VFS therefore requires no dependency
download. Release provenance, per-file hashes, and validation evidence are recorded in
`docs/reports/P0-02-dependency.md`.

## MEG safety and diagnostics

The reader supports the MEG-v1 layout encountered in all 36 archives of the current
three-layer corpus: little-endian filename and entry counts, length-prefixed filenames,
and 20-byte entry records. Counts, cumulative filename bytes, filename indices, offsets,
lengths, allocations and reads are bounded before use. A malformed active archive fails
the mount; a malformed discovery-only archive remains an individual probe error.

Stable codes:

| Code | Meaning |
|---|---|
| `EAWR-VFS-0001` | invalid, absolute or escaping logical path |
| `EAWR-VFS-0002` | logical/native item not found |
| `EAWR-VFS-0003` | native adapter I/O failed |
| `EAWR-VFS-0004` | case-insensitive loose/native component collision |
| `EAWR-VFS-0005` | truncated MEG structure |
| `EAWR-VFS-0006` | MEG entry is outside archive bounds |
| `EAWR-VFS-0007` | invalid MEG filename/path index data |
| `EAWR-VFS-0008` | parser/read safety limit exceeded |
| `EAWR-VFS-0009` | duplicate case-insensitive path inside one MEG |
| `EAWR-VFS-0010` | missing or invalid active manifest |
| `EAWR-VFS-0011` | invalid mount contract |
| `EAWR-VFS-0012` | informational: mod layer has no manifest of its own |
| `EAWR-VFS-0015` | MEG archive in format 2 or 3; only format 1 is supported |
| `EAWR-VFS-0016` | An append already exists in the mod with identical code (information) |

## Scanner

From the installation root used in `README.md`:

```text
asset_scan --profile eaw --game-root <install> --report out/vfs/eaw.json
asset_scan --profile foc --game-root <install> --report out/vfs/foc.json
asset_scan --profile remake --game-root <install> --mod-root <mod-or-data-root> --report out/vfs/remake.json
```

Reports contain only metadata: manifest declarations, missing declarations, active order,
one outcome per discovered archive, raw/effective counts, winners, shadowed provenance and
stable diagnostics. Root aliases replace private absolute paths. Full reports belong under
ignored `out/`; the compact committed summary is `plan/inventories/vfs-summary.json`.

`tests/vfs/test_asset_io_boundary.py` rejects native file APIs outside VFS/platform source
adapters. Entry points may still read CLI configuration and write reports, as required by
the shared Phase 0 boundary.
