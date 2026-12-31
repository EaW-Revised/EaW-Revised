# Submod patches

A submod can change a few values of another mod's file without shipping a copy of that file. It puts small patch files
below `Data/EAWR/Patches/`. Revised merges them in memory at every start and writes nothing. The original game ignores
them.

```xml
<patch>
  <file path="Xml/GameConstants.xml">
    <set sel="/GameConstants/Max_Build_Queue" value="15" create="yes"/>
    <set sel="/GameConstants/Space_Guard_Range" old="2000" value="750"/>
  </file>
</patch>
```

One `.eawpatch` file is one feature. It names every file it changes and applies completely or not at all.
`path` starts below `Data` and may name several files, separated by `|`.

## Actions

| Action | For | Settings |
|---|---|---|
| `<set/>` | one XML value | `sel`, `value`; `old` states the value the author expects; `create="yes"` adds the tag when it is missing. The address may end in `/@Attribute` |
| `<add>` | XML elements, written inside it | `sel`; `pos` is `append` (default) or `prepend` for a parent, `before` or `after` for a sibling; `repeat="yes"` allows an element that is already there |
| `<remove/>` | an XML element | `sel` |
| `<replace>` | an XML element, by the ones written inside it | `sel` |
| `<edit>` | any text file | `<find>` and `<put>`; an empty `<put/>` removes the text |
| `<append>` | Lua code at the end of a script | `file` names a file in the patch folder, or the code stands inside it; `replaces` and `adds` list its global functions |

`sel` is a path of tags from the root. `[@Name='x']`, `[Child='x']` and `[.='x']` narrow a step by attribute, child value or
own value.

## Rules

| ID | Rule |
|---|---|
| SMP-01 | Every address and every `<find>` matches exactly once. `matches="5"` or `matches="all"` (at least one) says otherwise. Where one match is wanted, places that overlap count each: two equal lines stand twice in a run of three. A higher number and `all` count places that do not overlap, because only those can all be replaced. |
| SMP-02 | White space does not count when values, addresses and texts are compared; upper and lower case do not count for XML. Every byte a change does not name stays as it is, with the file's own line ends. |
| SMP-03 | A value or text that is already the wanted one is done, with a note. That includes an insertion whose `<find>` still matches inside the text that `<put>` would give. A `<remove>` that finds nothing fails. |
| SMP-04 | A submod changes the file as the layers from its own downwards have it. Patches are merged from the weakest layer to the strongest, and within a layer by file name. |
| SMP-05 | When two submods set one value, the stronger one wins, with a note. `old` is compared with the value of the mod itself. |
| SMP-06 | A full copy of the file in a stronger mod wins over a patch below it, with a note. |
| SMP-07 | Added Lua stands in `do ... end` after the script, in the same chunk. A function in `replaces` must exist in the script or in one it requires, a function in `adds` must be new unless the whole append is already in the mod (see below), and replacing an unlisted function fails. |
| SMP-08 | A script that ends with a `return` takes no `<append>`. Compiled scripts and UTF-16 files cannot be patched, and a file that is not UTF-8 takes ASCII text only. |
| SMP-09 | An unknown action or setting fails, so a patch for a newer version of the format is never half used. |
| SMP-10 | Merged XML must be readable and merged Lua must compile. A file that the mod itself broke can be repaired with `<edit>`. |
| SMP-11 | The game does not start with a feature that does not fit. The message names the feature, the file, what was expected and what was found. `--eawr-skip-patch <name>` (`sim_headless --skip-patch <name>`) leaves a feature out. The name is its file name without `.eawpatch`; `<layer id>:<name>` means the feature of that one submod, and a bare name means every submod's feature of that name. `EAWR.exe` offers to start without exactly the features that do not fit, for that one game. Tools that only read files report it and go on. |
| SMP-12 | The merged bytes take the place of the file in the mounted view, with its path, layer and source. Match identity, script manifest, saves and the sealed view of a multiplayer match read them like any other file, so players need the same result and not the same patch files. |
| SMP-19 | A merge has limits, so that a small patch cannot use up the memory: 64 MB for one merged file, 256 MB for all files of one feature, 1,000,000 XML elements, matches of one `<find>` or words and signs of a script. A feature that goes past one does not fit. The same holds for a `<find>` that repeats itself so often that the search would not end. Notes have limits too, but they never stop a feature: one change gives one note of a kind, with the number of places and a shortened address, and past 1,000 notes the others of the feature are left out. |

### When a mod adopts a patch (SMP-07)

This addition affects modders. If the mod now defines every function in `adds` with identical Lua code,
Revised leaves the script unchanged and reports "already in the mod" in the launcher's patch view, the load
check and the load summary. The append must contain only those global function definitions, with no `replaces`.

Revised compares the last definition of each function at file level, including parameters, case and string delimiters.
Spacing and comments outside strings do not count. If several files could supply a required library, every
winning copy must match. A stronger mod can hide a library at the same path. A partial match, a different body, a reference to a file-level `local` or extra code alongside
an existing function still makes the feature fail. A global helper called by the function can have a different body.

## A patch from an edited copy

An author may edit a full copy of a file and let Revised write the patch file from it (`Vfs::draft_patch`, `src/vfs/patch_merge.cpp`).

| ID | Rule |
|---|---|
| SMP-18 | The patch says what the copy changes against the file as the mods and submods below it make it, and it is only given when merging it gives the edited copy back. White space, comments, upper and lower case and the order of XML children with a tag of their own are no change. At most 400 changes; past that the submod keeps its full copy. It makes nothing for a file the submod already patches. |

## Text strings

A submod lists only the strings it adds or changes, in `Data/EAWR/Text/<language>.txt`, for example `English.txt`:

```text
# Lines that start with # are notes.
TEXT_UNIT_EXAMPLE = Example Cruiser
TEXT_TOOLTIP_EXAMPLE = First line\nSecond line
```

| ID | Rule |
|---|---|
| SMP-13 | The file is UTF-8 with one string per line. The first `=` ends the name, and spaces around the name and the text do not count. `\n` is a line break and `\\` a backslash. A line without `=`, one without a name, one that is not UTF-8 and a second line for the same name are skipped and reported with their number; the game still starts. |
| SMP-14 | A name the mod has is changed, a new one is added, and nothing is removed. Names are matched exactly, with upper and lower case. The stronger submod wins, with a note. A new string that the player's language lacks comes from `English.txt`. |

## Interface icons

A submod ships its own icons as images, for example `Data/EAWR/Icons/I_BUTTON_EXAMPLE.png`. The file name without its extension is the
icon name.

| ID | Rule |
|---|---|
| SMP-15 | The game looks for an icon in this folder first and on the icon sheet second. An existing name replaces an icon, a new name adds one, and the sheet is never changed. PNG, TGA and DDS are read, directly in the folder. The stronger submod wins, with a note; within one submod the order is PNG, TGA, DDS. |
| SMP-16 | An image that cannot be read is reported and skipped, and the icon it would have replaced stays. A size other than that of the replaced icon is reported, because a button takes its size from its icon. |
| SMP-17 | Text lists and icons only change what a player sees. They belong to no feature, stay when one is left out, and never enter a match's content agreement, so players with different ones can play together. |

What was skipped is in the session's degradation summary (`EAWR-UI-0106`, `EAWR-ASSET-0015`).

These are project rules. The original game has nothing like it.

The merge is `src/vfs/patch_merge.cpp`; `Vfs::patch_features()` tells what became of every feature. The launcher asks through
`patches.list`, `patches.draft` and `patches.save` ([protocol](mods-service-protocol.md)), and the load check reports what does not fit.
Its conflict view shows a patched file as one that the submod wins over the mod whose file it changes, with the feature and its changes,
and marks a value that two features set. For an `<edit>` only the words it changes count, not those around them that `<find>` and `<put>`
both have; when it is not certain which words those are, no feature is named.
