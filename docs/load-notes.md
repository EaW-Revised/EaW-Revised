# Load notes

Load notes record authored content that is refused (class A), accepted under a
retail rule (B), or accepted with a safe degradation while retail behaviour is
unknown (C). They are diagnostics only: never simulation state or replay bytes.
Class A requires a cited refusal rule. Class C consumers clamp to their documented
representable range, skip the affected object/placement, or use a documented default.

## Public API

`eawr/core/load_note.hpp` defines `LoadNote`, `LoadNoteBuffer` and
`LoadNoteCollector`. A loader can return notes alongside its existing diagnostics.
Each partition exclusively owns a buffer; `append` and `runtime` perform no I/O,
callbacks or locking. After joining the phase, the simulation worker merges its
buffers into the match collector. No additional viewer main-thread battle work is
required. Runtime notes use `runtime`, which marks `runtime_degraded`.

Groups sort stock first, then by zero-based chain position, layer key and file.
Within a group, notes sort by file, line (null last), code, object, tag and the
remaining fields as deterministic tie breakers.
It retains one note per (code, file, object, tag), and one runtime note per
(code, object) across all phases of that match. Lexically first content wins when
duplicate producers disagree, independent of partition or merge order. Buffers
are drained at merge, and retained storage grows with unique notes. Use a new
collector (or `reset`) for a new match. Do not share a buffer between writers or
read a collector while its owner merges.

`clamp_note`, integer `saturate_note<To>` and `default_note` return the effective
value and append a class C note only when they change/default it. Supply the
authored spelling in the record; helpers never reconstruct it from parsed numbers.
The consumer supplies its sourced/default range; infrastructure invents no
game-specific limits. These helpers use arithmetic types; fixed-point consumers
can pass their integer representation. Runtime callers append their note through
`runtime` after applying their consumer's degradation.

Unit-table notes (motion, hangar, durability, damage and their rules) and the notes about a type or a part this
content leaves out (0251, 0451) take their `file`, `line` and layer from the
type's own definition, or from the GameConstants node of a rule; a rule left at its default names the
GameConstants file without a line. A value the type inherits (`Variant_Of_Existing_Type`) or takes from a
hardpoint definition (EAWR-LOAD-0458) still names the type's own definition, not the node that authored
the value. A tactical economy note (0350 to 0365) about a type's capture radius or time, pad rebuild time, build
attachment, build time or respawn time names the node that authored the effective value, so a tag a mod's layer or a
variant's base supplies is attributed to that file; its other notes name the type's definition. Notes about a player
(difficulty multipliers, credits, unit cap) carry no source. A note stamped once keeps its source. That provenance is diagnostic only and stays out of
content identity.

`bind_load_note_layers` resolves a source layer ID to its zero-based mounted mod
position or stock. Supply mod IDs and stock layer IDs separately. A mod ID takes
precedence if the same string occurs in both lists. The record's `file` is relative to the layer root, uses forward slashes, and
never contains an absolute installation/user path. VFS paths such as
`data/xml/gameobjectfiles.xml` meet that contract. The viewer resolves VFS aliases
to the selected profile's actual chain keys (Workshop or hashed folder keys).
Authored text is limited to 128 UTF-8 bytes, effective values to 256, and diagnostic
messages to 512, including `...[truncated]` when cut, without splitting a character.
Messages must use layer-relative paths; absolute-path suffixes are redacted before
publication. Code, object, tag, retail text, layer keys and paths have 512-byte
publication limits as a final bound.

## Sinks and JSON

`format_diagnostic(load_note_diagnostic(note))` uses the existing engine-log line
format and severity. It does not replace existing syntax diagnostics.
`platform::write_load_notes(user_data, header, notes)` atomically publishes two files beneath user data, each on its own (the main file first; the session copy is attempted whether or not the main file was written, and one that cannot be written is listed in `leftovers` and does not undo the main file). The folders below user data are entered one by one without following symbolic links or junctions and stay held while the files are written and old session copies are removed, so a folder swapped for a link meanwhile redirects nothing (`core::VerifiedFolder`):
`mods/cache/loadcheck/last-<sha256(profile-id)>/s/<session id>.json` (one file per session, never overwritten
by a later session; the newest 16 sessions of a profile are kept) and
`mods/cache/loadcheck/last-<sha256(profile-id)>/load-notes.json`, which is always the newest session's notes and is the
file the mods service and the launcher read. The hash is the same one used by the mods service's `last-<hash>.json`
marker. Unprofiled runs hash `chain:<chain_fingerprint>` instead. The session id is the degradation ledger's
(`docs/degradation-ledger.md`); a header without one is stamped with it. Redirected descendant folders/files are rejected. Call the sink during
loading or at match shutdown, never in a battle phase; publication failure never
changes content admission or match state.

The viewer publishes through `platform::LoadNoteWriter`: the chain fingerprint lists every file of the mods and of the game,
so a worker computes it and writes the files when it is known, and the menu does not wait for either. Until then only the
engine log has the notes. A viewer that closes first waits at most two seconds, then writes them with an empty fingerprint.
A load profile times the notes' log and ledger output as `load_note_output`, and the log says how long the fingerprint took.

The version 1 envelope contains `schema_version`, `session_id`, `chain_fingerprint`,
`profile_id` (string or null), `game_version` (the engine build identity),
`written_at` (UTC ISO 8601), `totals` (`{A,B,C}`), `truncated` and `groups`.
The fingerprint uses the exact shared mods-service loadcheck algorithm: engine
identity, ordered layer keys/root/tree fingerprints, then expansion/base trees.
An unavailable identity is empty, so readers treat the report as unverified.
The launcher can compare profile, fingerprint and build identity to mark it stale.
Every group contains `layer`, `file`, `totals`, `truncated` and `notes`.
Totals count all unique notes before publication limits, even if some are omitted.
Publication emits at most 1,024 notes and at most 512 KiB including the newline;
`truncated` is true when fields or entries are cut. A truncated group keeps its
full totals. Every note contains the following fields:

| Field | JSON type / meaning |
|---|---|
| code | string, stable `EAWR-LOAD-nnnn` |
| class | string, `A`, `B`, or `C` |
| layer | object: `mod_id` string and `chain_position` unsigned integer or null for stock |
| file | string, layer-relative path of the authoring source |
| line | unsigned integer or null |
| object | string, authored type or runtime instance identity |
| tag | string, XML tag or consumer field |
| authored_value | string, original spelling limited to 128 bytes |
| action | `refused`, `accepted`, `default_used`, `clamped`, `skipped_object`, `skipped_placement`, or `runtime_degraded` |
| effective_value | string, consumer value or description of omission |
| retail | string, rule ID plus one line, or `unknown` |
| phase | string, `load` or `runtime` |
| diagnostic_code | string, original validator diagnostic code, or empty |
| message | string, original diagnostic text with safe paths and UTF-8 truncation |

`eawr_loadcheck --notes [--json]` adds grouped output to the existing positional
invocation (`profile user-data report game-root [key index]`). Its normal report
and progress protocol remain available. Every pass replaces the canonical profile report
under user data; the listing reflects that pass, including an empty groups array
when there are no notes.

## Normalization seam

`normalize_owned_load_table(source, notes, normalize, validate)` copies a table,
normalizes that owned copy, checks its final invariants, and returns it. Family
normalizers must be deterministic and idempotent. `prepare_durability` is the
concrete seam shared by direct session creation, replay creation and land content;
its `normalize_durability(DurabilityTable&, LoadNoteBuffer&)` body is identity in
the infrastructure change. Family work supplies the normalization body without
removing the final validator. A second normalization, including replay playback,
must preserve both effective content and replay bytes.

```cpp
core::LoadNoteBuffer notes;
auto table = prepare_durability(authored, notes); // owned copy -> normalize -> validate
// Unit-table loaders can likewise accept an optional LoadNoteBuffer* side channel.
auto session = TacticalSession::create(setup, content, &notes);
core::LoadNoteCollector collected;
collected.merge(notes);
```

All four session create/from_replay overloads accept an optional final
`LoadNoteBuffer*`. Notes stay outside session state. Platform startup collects
them and invokes `LiveSession::Options::load_note_sink` synchronously before the
simulation thread starts. The viewer merges them with catalog diagnostics and
publishes the profile report. Recovery reconstructs through the same normalizer
without invoking a presentation sink. Runtime family consumers own partition
buffers and merge them on the simulation owner at a joined phase boundary;
only load/shutdown code publishes them.

The mod load check (`eawr_loadcheck`) report groups engine diagnostics by code. Each example
now ends with `(file <logical path>:<line>:<column>)` when the diagnostic has a location, so
a malformed XML file (EAWR-XML-0001), including one nothing references, is named in the
report. A group also counts its rows per layer and file ([protocol 1.22](mods-service-protocol.md)).
Only the report changes; loading is untouched.

`EAWR-LOAD-0155` (a rate outside the supported range) is not reported for a type without a locomotor: its rates
are still clamped the same way, but player move orders and the AI skip such types.

## Code allocation

Ranges are centrally assigned; never derive a code from diagnostic text.

| Range (`EAWR-LOAD-`) | Owner / family |
|---|---|
| 0001–0099 | Infrastructure; 0001 = missing registry include, XML R-10; 0002 = report sink warning; 0003 = XML header compatibility retry; 0004 = skipped unparseable XML file (a registered file only, XML R-12; an unreferenced file leaves a diagnostic, no note); 0005 = duplicate object Name (all kept); 0006 = a game-object element with no Name, left out of the object table (retail unverified in the debug build); 0007 = a variant the ten-pass load left incomplete, kept with its own state (RGC-74); 0019 = an object, hardpoint or tag name at or past the length the debug build asserts, kept whole (ML-29) |
| 0100–0149 | Tactical durability and damage |
| 0125 | Malformed destroyable hardpoint Health: leading number kept when only trailing text is ignored (AU-82), largest fixed value for a number beyond the range (LSL-P1), otherwise zero / HD-06 destroyed-slot fallback (class C; retail malformed-input handling unverified) |
| 0126 | `Diminishing_Firepower` list entry read as the retail float parse does (leading number, text 0, huge saturates; class A, LSL-P1), or an empty/`TBD` entry dropped so the pairs after it shift; a plain trailing `f` stays quiet (legacy EAWR-8608) |
| 0150–0199 | Motion |
| 0161 | Craft, squadron or hangar value kept at the nearest edge the squadron table accepts; class A, LSL-P1, DEV-50 (legacy EAWR-8608) |
| 0200–0249 | Fighters and garrisons |
| 0250–0299 | Stealth and ability/combat globals |
| 0253 | Weapon recharge, pulse delay, range, attack or flight distance or cone kept at the nearest edge the combat table can hold (a negative or over-limit timing, a saturated range or cone); class A, LSL-P1, DEV-47 (legacy EAWR-8608) |
| 0300–0349 | Visibility and fog |
| 0350–0399 | Tactical economy |
| 0400–0449 | Lobby and registry |
| 0450–0499 | Placement and per-type skip; 0452 = TED position not representable in Q24; 0453 = TED orientation not representable in Q24; 0454 = duplicate footprint type CRC; 0455 = colliding TED placement type CRC uses the first catalog definition; 0456 = a non-station hangar authors a starting complement but has no fighter bay, or no squadron resolves in any mode (a resolving campaign tier still launches), so it launches nothing; 0458 = a fighter-bay hardpoint resolves neither `Attachment_Bone` nor `Fire_Bone_A`, so it launches from the world origin (FL-05a) |
| 0500–0549 | Scoring |
| 0550–0599 | Tactical AI |
| 0600–0649 | Tactical runtime arithmetic |
| 1000–1999 | Galactic lane, subdivided by its coordinator |
| 2000–2049 | Materials and shader routes; 2000 = a visible model layer names a shader program that no renderer route handles (no adapter, alias, planet, environment or built-in route, no native translation): the layer is not drawn. One note per layer and shader name, found by a header-only scan of every winning `data/art/models` file in the load check (`scene::audit_model_shaders`); class C, action skipped_object, the example model in `file`. 2001 = the mod ships an effect file that one of our own shaders would draw but was not checked against (`scene::changed_effects`; the table of checked versions and what counts as one: `docs/behaviour/checked-effects.md`). The note says what draws the models: the standard shader while the shader translation is off, else the mod's own file where it can be translated. `authored_value` holds the version's fingerprint. One note per effect, only in the load check report; class C, action accepted, the effect file in `file`. 2002 = an ordinary object uses an effect that only the sky of a map is drawn with (`Skydome.fx`, the starfield effect; `scene::sky_effect_notes`): that part of the object is not drawn. Models that only skies name, and models a space map draws as its backdrop, give no note. One note per layer and shader; class C, action skipped_object, the first such model in `file` |

The worked example preserves XML R-10: an unavailable initial include remains
omitted and its existing diagnostic/health count stays intact. Its additional
class B note points at the registry's authored `File` element. Unparseable XML files are skipped with a separate note; unreadable admitted
files retain their existing handling.
