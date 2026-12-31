# Checkpoint format EAWRCKP v1

Galactic save files use a disk envelope when compression reduces the file size. It contains the eight ASCII bytes
`EAWRDFL1`, the canonical length as a little-endian 32-bit integer, and a level-1 zlib stream. Readers accept
both this envelope and the original EAWRCKP bytes. Multiplayer save transfers advertise and send the canonical length.

The one authoritative checkpoint of a game session, as the M3 galactic architecture decides
(legacy EAWR-2015): player saves, multiplayer resync and join (legacy EAWR-250), and the galactic capacity
measurement (legacy EAWR-252) all use it. It is the remake's own format; the remake never reads the
original game's saves, by owner decision (legacy EAWR-684). It is distinct from the presentation snapshot
`EAWRTSN` and from the replay formats ([multiplayer readiness](multiplayer-readiness.md#a-restorable-snapshot-is-a-new-format)).

Code: `include/eawr/checkpoint/`, `src/checkpoint/` (library `eawr_checkpoint`). The container
knows sections as bytes; each section's owner encodes and validates its own. Tests:
`tests/galactic/checkpoint/`.

All integers are fixed-width little-endian. The payload is canonical and uncompressed: one
encoding per state and no padding. History's sourced economy/military samples
retain IEEE binary32 interchange bits; their arithmetic uses the integer-only
authoritative backend (GREF-26), without host floating operations. Compression and chunking are transport
details. A checkpoint over 1 GiB fails the save; nothing is ever truncated.

## Capacity and continuation qualification

`galactic_checkpoint_capacity` exercises distributable CPU-only checkpoints at completed
tick 2, with eight players, two live Lua scheduler graphs and the following synthetic loads:

| Planets | Fleets | Fleet members | Reachable nested Lua rows per host |
|---:|---:|---:|---:|
| 8 | 16 | 64 | 32 |
| 150 | 128 | 2,048 | 256 |
| 4,096 | 1,024 | 32,768 | 4,096 |

Measured 2026-10-28 using the Windows MSVC Release area test at `c2bbbca9`
(CPU only, alongside the other focused CTests):

| Planets | Checkpoint bytes | Decoded section bytes | Capture ms | Restore ms | Working set bytes | Process peak bytes |
|---:|---:|---:|---:|---:|---:|---:|
| 8 | 18,645 | 18,101 | 1.934 | 4.358 | 8,003,584 | 8,138,752 |
| 150 | 194,301 | 193,757 | 10.582 | 36.534 | 9,756,672 | 10,719,232 |
| 4,096 | 3,270,261 | 3,269,717 | 171.788 | 9,135.867 | 32,849,920 | 48,087,040 |

All three restored with zero historical simulation ticks and exact recapture. The
largest fixture uses 3.119 MiB (4.873% of the cap), leaving 63,838,603 encoded bytes
of headroom for this fixture. Its observed 9.136-second restore is a material cost
despite the small byte count; the byte cap alone does not qualify a live recovery
deadline or a main-thread restore. The 45.859 MiB process peak has the scope below.

The large case reaches the current **graph-enabled** planet limit in setup validation,
not a retail or mod planet limit. Each Lua row retains a number, a 64-byte string and
a nested table. The test fails on capture refusal or a checkpoint exceeding 67,108,864
bytes, verifies exact recapture/state equality, and requires zero replayed restore ticks.
Its `CHECKPOINT_CAPACITY` observations report total encoded bytes, decoded section bytes,
capture/restore microseconds and Windows process working-set/peak working-set bytes.
The peak is cumulative over the three cases and includes the original owner, restored
owner, verification recapture and parsed checkpoint; it is not an isolated allocator
measurement of the new owner. Non-Windows runs report zero for unavailable process
memory observations. Timings and memory observations are not regression thresholds.
These fixtures qualify their listed state only: they do not bound every combination
of fog, production queues, native AI caches, retained battles or mod-authored Lua graphs.

Uncompressed transfer serialization time is `checkpoint_bytes * 8 / bits_per_second`.
For the measured checkpoints the corresponding payload-only times are:

| Planets | 20 Mbit/s, seconds | 100 Mbit/s, seconds |
|---:|---:|---:|
| 8 | 0.007458 | 0.0014916 |
| 150 | 0.0777204 | 0.01554408 |
| 4,096 | 1.3081044 | 0.26162088 |

Eight copies of the largest checkpoint retain 26,162,088 bytes of staged payload;
eight receivers sharing 20/100 Mbit/s host egress require at least 10.4648352/
2.09296704 seconds of payload transmission. These are byte-based lower bounds,
not measured transport or catch-up latency, and exclude retained command logs.

At the complete 1 GiB budget this is **429.4967296 seconds at 20 Mbit/s** and
**85.89934592 seconds at 100 Mbit/s**, per receiver, before protocol overhead, latency,
restore or catch-up. For eight receivers sharing a single host egress link the aggregate
payload is 8 GiB: at least 3435.9738368 or 687.19476736 seconds respectively. Neither the
old 43.75 MiB estimate nor compression savings establish capacity. A bounded transfer
must budget its staged bytes separately from restored-owner memory and retain clean
oversize refusal; increasing a transport queue is not a capacity qualification.

The AI continuation qualification (legacy EAWR-4477) uses the real checkpoint at tick 2,
fresh perception/usability owners, and 90 continued production-site admission decisions
on 1/2/4/8 workers. The version-4 usability component saves policy 4's producer timestamp and ordered
site list in both archive and record digest. The restored publication retains the same
list before its saved ten-second deadline.
`GalacticWorld::goal_reachable`, used by the production selector, reads that publication
directly. Exact recapture and equal native hashes alone cannot establish decision parity.
`galactic_ai_checkpoint_drift_qualification` now requires zero decision and hash differences;
it is a bounded selector-admission witness, not an installed-campaign order trace.
The measured run at `c2bbbca9` produced **90 differing decisions and zero state-hash
differences** on each of 1, 2, 4 and 8 workers. Thus equal archive hashes demonstrably
miss this gameplay-input divergence.

The shared format freeze retains the ordered policy-4 site IDs for every retained
player/planet row in `GALACTIC_USABILITY`, including the value in the record digest as
well as capture/restore. Its timestamps, pending invalidations and publication revision
already persist. Rebuilding from current inputs would refresh a historically retained
value without proving equivalence to its pre-save producer inputs. The shared freeze updates the component/domain versions and changes
the divergence witness into an equality assertion. Derived execution
routes and component-size publications remain reconstruction responsibilities; this
finding does not establish another missing persisted field.

## Header: exactly 304 bytes

| Offset | Width | Field | Rule |
|---:|---:|---|---|
| 0 | 8 | magic | ASCII `EAWRCKP` followed by zero |
| 8 | 2 | format_version | 1; any other value is refused (`EAWR-CKP-0102`) |
| 10 | 2 | flags | bit 0 a battle is in progress, bit 1 galaxy sections present, bit 2 a command is sealed; other bits refused |
| 12 | 4 | rules_version | the build's simulation rules version |
| 16 | 4 | state_encoding_version | the build's state encoding version |
| 20 | 4 | reserved | zero |
| 24 | 32 | numeric_abi | identity of the Lua numeric ABI; zero without Lua state |
| 56 | 32 | lua_save | identity of the Lua save format; zero without Lua state |
| 88 | 32 | content | content identity (the unit tables' identity for a battle) |
| 120 | 32 | campaign | campaign identity; zero outside a galaxy |
| 152 | 32 | mod_list | identity of the mod load order; zero without mods (reserved for mod support) |
| 184 | 8 | seed | the session seed |
| 192 | 8 | completed_tick | the completed session tick |
| 200 | 8 | galactic_frame | the galactic frame; zero outside a galaxy |
| 208 | 8 | frontier_tick | the last sealed command's tick |
| 216 | 4 | frontier_seat | the last sealed command's seat |
| 220 | 4 | section_count | at most 64 |
| 224 | 8 | frontier_sequence | the last sealed command's sequence |
| 232 | 32 | input_digest | the digest of every input through the frontier |
| 264 | 8 | payload_length | exactly the bytes after the header |
| 272 | 32 | payload_sha256 | SHA-256 of the payload |

The frontier fields are zero unless flag bit 2 is set. The frontier's owner, the session that
seals commands, defines the input digest. A battle outside a galaxy seals its last command under
its tactical player (the tactical layer has no seats) and its digest is the SHA-256 of the
child log's embedded replay.

**Compatibility.** A checkpoint loads only into a build whose rules, state encoding, numeric ABI,
Lua save, content, campaign and mod-list identities are all equal: anything else is a clean
refusal, "saved by another build" (`EAWR-CKP-0103`), naming the first identity that differs. A
migration policy for player saves is a later decision.

## Sections

The payload is `section_count` sections in strictly ascending ID, each a 16-byte header (ID u16,
version u16, flags u16 with bit 0 = required, reserved u16 = 0, length u64) and its bytes.
An unknown section marked required is refused (`EAWR-CKP-0107`); an unknown optional section is
skipped. IDs from 0x8000 are never part of a state hash.

| ID | Section | Holds | Status |
|---:|---|---|---|
| 1 | session | allocator, clocks, pause depth, speeds, per-seat sequence cursors, accepted future commands, pending dialog and vote state | galaxy sections (legacy EAWR-1983) |
| 2 | seats | the seat table | v1, below |
| 3 | players | identity, accounts, tech, locks, histories, AI references | galaxy sections |
| 4 | planets | control, bases, slots, structures, modifiers, corruption | galaxy sections |
| 5 | fleets | members, orbit and slot, path, speeds, flags | galaxy sections |
| 6 | production | both queues per planet, AI prequeues; each planet's offer table is a pool index | galaxy sections |
| 7 | conflicts | queues, rosters, conflict context | galaxy sections |
| 8 | victory | conditions, pending result, waits | galaxy sections |
| 9 | scripts | one scheduler save per Lua host ([Lua persistence](lua-persistence.md)) | galaxy sections |
| 10 | child-log | a battle as its entry and commands | v1, below |
| 11 | child-state | a battle's full state | v13, below |
| 12 | mod-list | ordered mounted mod descriptions | v1 |
| 13 | tactical-return | persistent hero returns, upgrades and structure markers; latest tactical result and its conflict context | v1 |
| 14 | galactic-ai | completed boundary and versioned native AI components, including retained funding and the async lane's pending slices plus, when it is not empty, the queue of world events the AI has not received yet (`galactic-async`; optional trailing block tagged `eawr-gcai-lane-inbox` v4: v2 (legacy EAWR-6378) actor notifications carry the world scripts' AI-usage writes; v3 (legacy EAWR-6917) the story's AI control switches are queued until the next window start; v4 (async step 2b) refusal entries carry the consequence of a hop or purchase the world refused while a slice applied (kind 8: consequence kind, player, fleet or purchase identity, the movement requests the hop leaves open). A refusal raised inside a window stands behind the queue and is in the per-tick hash only from the window's last tick on (legacy EAWR-12990); a load inside a window keeps it waiting. The block is absent only when the queue is empty and no applied control switch is recorded), followed on the async schedule by the billing view (`eawr-gcai-billing-view` v4: the visible and pending window publications, each with the AI funding ledgers, the purchase billing rows, the AI-owned native sync digests, the AI scheduler sync hash, the plan scripts' story-plot edits, the window's load diagnostics, its runtime load notes and the AI's GlobalValue writes, plus the credit and bill log since the visible one; absent while no publication exists) and the story-owned GlobalValue store (`eawr-gcai-story-globals` v1; async schedule only), followed by the actors the async stage lost that the world has not yet applied or has refused (`eawr-gcai-stage-losses` v1: per actor the window's snapshot tick and the virtual tick of the slice that holds the loss; optional trailing block, zero bytes when the set is empty, so a save without a pending stage loss is unchanged) (legacy EAWR-6337), followed by a window the AI finished that the world has not adopted yet (`eawr-gcai-finished-window` v1, async step 3b: the AI tick that adopts it, the window's batch (snapshot tick, identity frontier, lane floor, slices) and its billing publication; optional trailing block, written only while such a window waits, which happens only on a test schedule that adopts a window's output after the window, so production saves are unchanged) | v2 (native state v2, lifecycle v3, outbox v2, lane inbox v4, billing view v4, story globals v1, stage losses v1, finished window v1; an older lane inbox or billing view block no longer loads, no back-compat before 1.0) |
| 15 | galactic-abilities | live ability preparations and lifecycle | galaxy sections |
| 16 | campaign-scoring | ordered build, death and ownership counters | galaxy sections |
| 17 | galactic-owner | full world/session barrier, consumed and future command/native cursors, admission queues, child owners and the story plot state, including pending actor changes and their AI-usage writes; each planet's production offer table is a pool index | galaxy v56 |
| 18 | land-state | terrain identity, Domination hold, start light, occupancy, squad paths, movement, base shields, bombardments, bombing runs, weather, and retained contacts | optional v67, absent for space |
| 20 | tactical-host | a standalone battle's script host: Lua scheduler, routed script commands, routing cursors, native AI | skirmish saves, v2, below |
| 21 | offer-pool | the one copy of every planet's production offer table and, since v88, of the income offer basis | required, galaxy v56, [Offer pool](#offer-pool) |
| 22 | battle-debug | a battle used debug commands: first tick, count, last inner opcode (marker for the Load list); written only when used | optional, standalone battle saves, v1 |
| 23 | debug-console | the GC debug-used latch: first tick u64, count u32, last verb u16 (version 1); while a faction holds the instant build switch, version 2 appends a u32 count and that many u32 player ids, ascending | optional, galaxy saves; ABSENT unless a debug command was applied, so a clean save's bytes are unchanged; inside the multiplayer-resume capture commitment when present (legacy EAWR-8377) |
| 0x8000 | presentation-hints | the saving player's screen: camera, control groups, map selection and summaries; never hashed | player saves |
| 0x8001 | live-input | deferred local orders and future command envelopes outside the completed simulation frontier | live player saves, v3; v4 when its two recordings reference the offer pool (every live save of a galaxy checkpoint) |
| 0x8002 | campaign-identity | authored campaign/set/difficulty, saving seat/faction and optional custom startup economy/hero/auto-resolve values (WGP-190), and the player names | player saves of authored campaigns, v3; v4 only when the campaign always auto-resolves; v5 for a save of one PC after its match ended |
| 0x8003 | build-identity | UTF-8 `core::build_identity()` of the build that wrote the save (legacy EAWR-8648); a restore refusal reads it to say older, newer or different version; absent = made before the section | player saves from the live session and skirmish saves, v1 |
| 0x8004 | seating-record | who held each logical seat when a multiplayer galaxy save was written: u32 count, then per seat u32 seat ID, u32 name length (at most 64 bytes, UTF-8) and the lobby display name (legacy EAWR-9796); never hashed, outside the multiplayer-resume capture commitment | multiplayer saves from the live session, v1; absent = made before the section |
| 0x8005 | name-record | the names behind the numbers of a galaxy save: types with their class and a short fingerprint, planets, routes, factions, numbered abilities and the checksum of every campaign script; no loader reads it; never hashed, outside the multiplayer-resume capture commitment | saves of prepared campaigns from the live session, v1; absent = made before the section |
| 0x8006 | script-text-record | the text of the mod scripts the campaign's story and objects run; the original game's scripts are named without their text; no loader reads it; never hashed, outside the multiplayer-resume capture commitment | saves of prepared campaigns from the live session, v1; absent = made before the section |

### Record versions

Every tagged or versioned record of a save, as the code has it. `docs/registries/save-records.json` also names the functions
that write each record and keeps a fingerprint of the fields they write. `tools/ci/save_record_guard.py` (one of the main
guards) fails when the fields change and no version of the record moves. After raising a version, `--update` stores the
fingerprints and writes this table. A change that writes the same bytes is stored with
`--update --same-bytes <record> "<why>"`.

<!-- save-record-versions: begin (written by tools/ci/save_record_guard.py --update) -->
| Record | Version | Holds |
|---|---:|---|
| container | 1 | the header and the section framing |
| seats | 1 | section 2 |
| child-log | 1 | section 10 |
| child-state | 13 | section 11 |
| child-state-layout | 38 | the base layout number at the head of section 11; optional layouts add their bits |
| land-state | 67 | section 18 |
| tactical-host | 2 | section 20 |
| battle-debug | 1 | section 22 |
| galaxy | 92 | sections 1 to 9, 15 to 17 and 21 |
| galaxy-state-encoding | 27 | the galaxy's canonical state bytes |
| mod-list | 1 | section 12 |
| mod-description | 3 | the mod descriptions inside section 12 |
| campaign-owner | 9 | the campaign owner bytes inside section 17 |
| campaign-battle-host | 5 | the running battle's host inside section 9 |
| tactical-return | 1 | the hero returns, markers and upgrades at the head of section 13 |
| hero-returns | 2 | the hero return rows |
| multiplayer-resume | 1 | section 19 |
| galactic-ai-section | 2 | section 14 |
| debug-console | 1 | a debug verb, also the content of section 23 (section version 2 with the instant build switch on) |
| victory | 2 | the victory section's payload |
| income | 3 | the income state |
| population-census | 2 | the population census |
| economy-corruption | 3 | the corruption economy |
| observer-setup | 3 | the observer setup |
| ability-setup | 17 | the galactic ability setup |
| ability-state | 11 | the galactic ability state |
| retreat | 3 | the battle's retreat state |
| lua-battle | v5 | a battle's Lua scheduler |
| lua-campaign | v5 | the campaign's Lua schedulers |
| lua-query | v2 | a query scheduler |
| battle-ai | v16 | the AI players of a battle |
| battle-ai-host | v4 | the native part of a battle's script host |
| battle-scoring | v3 | the scoring script inside battle-ai-host |
| story-battle | v2 | a story battle's plots around its script host |
| campaign-goals-domain | v4 | the campaign AI goals |
| campaign-goals | 23 | the campaign AI goals' payload |
| campaign-ai-lifecycle | 3 | the campaign AI players |
| campaign-ai-lifecycle-domain | v2 | the campaign AI players' domain |
| campaign-ai-envelope | 2 | the component list of section 14 |
| campaign-ai-funding | 5 | component funding |
| campaign-ai-perception | 6 | component GALACTIC_PERCEPTION |
| campaign-ai-markup | 1 | the plan markup inside GALACTIC_PERCEPTION |
| campaign-ai-usability | 4 | component GALACTIC_USABILITY |
| campaign-ai-production | 11 | component galactic-production |
| campaign-ai-freestore | 3 | the free store inside galactic-production |
| campaign-ai-execution | 1 | component galactic-execution |
| campaign-ai-outbox | 3 | component galactic-async |
| campaign-ai-inbox | 4 | the world events the campaign AI has not received |
| campaign-ai-billing | 4 | the billing view of the asynchronous campaign AI |
| campaign-ai-globals | 1 | the story globals of the asynchronous campaign AI |
| campaign-ai-stage-losses | 1 | the actors lost by the asynchronous stage |
| campaign-ai-stage-losses-window | 2 | the same with a finished window |
| campaign-ai-takeovers | 1 | optional last block of galactic-async: when a human last took each AI faction |
| campaign-ai-finished-window | 1 | a finished window that is not adopted yet |
| live-input | 3 | section 0x8001 with its own offer tables |
| live-input-pooled | 4 | section 0x8001 with pooled offer tables |
| campaign-identity | 3 | section 0x8002 |
| campaign-identity-auto-resolve | 4 | section 0x8002 of a campaign that always auto-resolves |
| campaign-identity-one-pc | 5 | section 0x8002 of a save one player made after the match ended |
| seating-record | 1 | section 0x8004 |
| name-record | 1 | section 0x8005 |
| script-text-record | 1 | section 0x8006 |
| skirmish-hints | 4 | section 0x8000 of a skirmish save |
| campaign-hints | 8 | section 0x8000 of a campaign save |
| child-parking-sides | 33554432 | optional section 11 layout bit for parking side fields |
| child-script-stances | 134217728 | optional section 11 layout bit for directional script stances |
| campaign-start-relations | 512 | optional campaign extension 10 bit for directed starting relations |
<!-- save-record-versions: end -->

### Seats (ID 2, version 1)

A u32 count bounded by the checkpoint byte budget, then 16 bytes per seat in strictly increasing seat ID: seat ID u32,
player u32, kind u8 (1 human, 2 AI, 3 script), active u8 (0 or 1), reserved u16 = 0, lobby slot
u32 (0xffffffff none). Players own and seats command (the coop seat decision of the M3 architecture): a player may have several seats
(coop), up to nine human command seats cooperate or occupy up to three opposing human owners, and every AI player and
script host has a seat of its own. A battle outside a galaxy seats each commandable player once,
seat ID = player ID, human when the recorded lobby says so.

The `eawr::checkpoint::Seat` row is a versioned tactical checkpoint DTO. It remains
separate from `eawr::sim::galactic::Seat` in the [galactic replay format](galactic-replay-format.md):
that v1 row is 18 bytes, places the lobby slot before the active flag, and stores an explicit
human side ID; this 16-byte v1 row validates human ownership through its player IDs. The separate
namespaces preserve both formats. A shared in-memory controller model and typed seat ID
will be consolidated in a later change without conflating these wire encodings.

### Galactic script host (ID 9, version 1)

`GameSession` owns the optional `ScriptedGalacticSession`. Section 9 begins with a little-endian
u32 presence: zero is the unchanged four-byte unscripted stub; one carries the host save.
Other values are refused. The present payload is, in order:

- u64 completed galaxy tick and u64 galactic frame;
- length-framed world digest, script digest, AI scheduler save and story scheduler save;
- u64 pending-order count, then each order's u64 service tick, issuer and sequence, framed verb,
  and typed argument list;
- u64 routing-cursor count, then ascending u32 seat / u64 next-sequence rows;
- u64 exhausted-seat count, then ascending u32 seats.

Strings use u64 byte lengths. Values use a u8 kind (nil, boolean, binary64 number, string,
handle, list = 0 through 5), followed by no bytes, u8 boolean, u64 number bits, framed string,
u32 handle kind / u64 ID, or u64 list count and recursively encoded values respectively.
Booleans are zero or one. Nested lists are bounded by the scheduler's depth limit. Counts and
lengths are checked against the available bytes before decoding; duplicate or noncanonical
rows, malformed types, trailing bytes and mismatched barrier/digests are refused.

Accepted script orders enter the parent's canonical command envelope. Loading imports
the saved world/session barrier directly without historical simulation steps, then restores both scheduler graphs,
pending orders and routing cursors at the saved galaxy barrier. Pinned scheduler factories
reinstall modules and bindings; the host configurator reinstalls pure translators and engines.
Scripts freeze while a tactical child owns the tick. On return, galaxy reconciliation advances
its completed tick to the shared session frontier without servicing Lua. The story scheduler's
service tick can therefore lag the saved galaxy tick; it must never be ahead. Its mode frame
still matches the saved galactic frame. The galaxy and script digest together
contribute to the whole-game state hash, including while the child runs. Unscripted sessions
retain their existing hashes and checkpoint bytes. Hidden mutable engine adapter state remains
an adapter-owned save/hash seam. Mid-schedule, paused and pending-order restoration is checked
against uninterrupted continuation on 1/2/4/8 workers.

### Child log (ID 10, version 1)

| Width | Field |
|---:|---|
| 8 | completed tick of the battle |
| 32 | the battle's state SHA-256 at that tick |
| 4 | conflict record length (at most 1 MiB) |
| n | conflict record: the galactic session's hand-off record; empty for a battle outside a galaxy |
| 8 | embedded replay length: exactly the rest of the section |
| n | a [tactical replay](replay-format.md) v2 to v5: the battle's setup and every command it accepted, executed or still queued, in canonical order |

The embedded replay's final tick is canonical: the completed tick, or one past the last queued
command's tick when that is later. The replay must re-encode to the same bytes. The session's
owner supplies its future command log at save time, and the save compares every key and payload
against a copy of the battle's pending queue. An equal-sized but different queue is refused.

**Legacy restore re-simulates.** The battle is rebuilt from the replay with the content its setup
names and stepped to the completed tick; its state hash and queue length must equal the saved
ones, or the load fails (`EAWR-CKP-0110`). The load costs one tick of simulation per completed
tick of the battle; `RestoreWork` counts the ticks re-simulated and the bytes read. The
child-state section replaces this once a battle's full state can be restored; a reader then
accepts both.

### Land state (ID 18, version 67)

Version 67 appends the active MOVE rate in fixed-point frames per tick to each walker record
with a first end clip. This preserves the stop window after a moving turn (LR13-18/24).

Version 66 adds the weapon animation clocks after the target map of the land combat record: a count, then for each
unit in ascending ID order its ID and the playing and outgoing clip, the playing and outgoing attack variant (one byte
each), eight fixed-point values (blend length, playback step, outgoing step, cursor, outgoing cursor, blend weight,
facing and roll), the completed tick of the last shot (u64, zero before the first) and the frames left in the
attack stance (u32). A load refuses a clock whose unit is not live or whose values are out of range. 64 and 65 are
reserved for other changes.

Version 63 keeps version 62's layout. It marks the base shield power gate (LBS-03): the land content identity now carries
whether each base shield type needs base power.

Version 62 adds to each garrison record (LC-38), after its fade frames, the tick its walk to the entrance last found no
reachable spot (optional u64; only a walking record has one).

Version 61 adds the identity of each bomber's live object at the end of its bomber record (LC-60, LC-61). A load refuses a bomber that is not a live object of its run's player and its row's bomber type, or one bound to any other land record.
Version 60 adds the bombing run records after the bombardment records, one per bombing run row in row order: the player, availability, whether a run is under way, the due frame, the frame of the last run, the run heading and the bombers of a run under way (position, path end, marker, pitch, state, next fire frame, burst count) (LC-58..61). 58 and 59 are reserved for other changes.

Version 57 appends the attack leg to each flying member after its secondary facing (LR6-18).
One byte identifies no leg (0), approach (1) or extension (2). An active leg adds two fixed-point
values, the goal height and the original horizontal distance to the waypoint. The latter preserves
the speed limit across a reload. The terrain target holds the waypoint XY. An approach refreshes
its height from the target each tick. An extension retains its assigned height.
Version 56 adds three ongoing land effects after the Force lightning: an indigenous spawner (effect tag 23), a spawned
unit's home (tag 24) and a wandering unit (tag 25) (WGT-104..107, WLEN-46).
Version 55 adds the restart tick of each land contact row (one u64, zero for none), after its retry count (WLPA-105). A tick
more than two ticks after the saved movement tick is refused.
Version 54 adds the running Force lightning casts (WLAB-42, effect tag 22): the caster, the start tick, the tick its clip ends and the
victims in the order they were struck.
Version 53 adds the hover state (LR13-26) at the end of each walker record: the member's height off the ground (fixed) and one
byte that is set while it comes down. A height above the type's `Hover_Height` is refused.
Version 52 appends the optional script view after the invulnerability flag of each hidden garrison unit.
When present, the view includes both the capture and reveal disable counters. These fields enter the land
state hash while the squad is inside or waiting to exit, even if no live unit has script flags.
Version 51 ends each land conversion record with a one-byte conversion-blast mark: a unit a conversion blast turned keeps it, also after a
later owner change (WLAB-83). 42, 43 and 48 to 50 are unused.
Version 47 adds the orbital bombardment records, one per bombardment row, after the units crossing a base shield dome (LC-64..68).
Version 46 adds the units crossing a base shield dome after the shield states: unit, shield and meeting point (LBS-07).
Version 45 adds the base shield states after the ability motion records (LBS-02/03).
Version 44 adds to each drain effect (WLAB-55) the tick its caster may drain again (u64, 0 while the drain runs). A resting record
keeps no victim.
Version 41 adds the running weather (WLEN-04 to WLEN-14) at the end of the section of a map with environment records: the
weather's random stream (u64), then the loaded flag, pattern, easing flag, timer, frames served, type, strength and number of
changes. The record it runs in is version 40's start light. Other maps write nothing extra.
Version 40 adds the light the battle started in (R-SEL-03): one u32, the index into the map's environment records, after the Domination hold. An index the map does not have is refused.
Version 32 adds the displacement a walker committed on its last step (two fixed), after the turn-only flag of each walker
record that has pivot clips. The next braking step continues along it (legacy EAWR-11841).
Version 31 adds the timed trooper drop from a walker (effect tag 21): the carrier, the squad, its company, the start tick and the riders of the current wave.
Version 30 adds the active melee duels, with their paired animation clocks, between the ongoing effects and the walker records (LDU-02).
Version 29 adds the walker pivot: its timing, the committed turn step and the turn-only chase orders.
Version 28 adds the authored walker stride, the stop selection and the playback cursor (LR13-18).
Version 27 adds the ongoing land effects, each with its tag, in activation order (WLAB-44..46).
Version 26 adds the hover hull heading and the independent turning coefficients (WLPA-102).

Version 25 adds the LC-71 Domination hold immediately after the Clear bit. A presence
byte of 1 precedes the recipient (u32) and remaining service count (i64). A zero
byte means no hold. These fields and the version enter the canonical land hash.
Restore checks the objective roster against live owners and resumes the saved count.
It never starts a hold from the roster. Both land version words must match version 67.

Version 24 changes how a transport's deployed group count identifies the consumed prefix of
`Company_Units` (LR5-11). For each successful call, start at the next authored entry. Consume one
entry if it has `Create_Team` off. Otherwise consume the remaining entries up to `Max_Squad_Size`,
or all remaining entries if the limit is absent. Placement failures and casualties can leave gaps
in that prefix. Earlier counts can point to a different entry with the same surviving objects,
so both the outer and embedded land versions must match. The field layout is unchanged.

Version 23 adds one u64 after the statistics of each pending path search, before the visited nodes.
It records cumulative work when the current pass began. Width repair charges the failed width check
and subsequent search steps against its own limit, including after an occupancy restart. A save may
capture the step that crosses that limit before the next step rejects the route.
The section version and search records also contribute to canonical land state.

Version 22 (landing transport, LR5-19) removes the finalize frame from each landing. After the free-garrison
flag it stores the phase (u8), phase start and unload deadline (u64 each), deployed group count (u32)
and ascending pending object ids (u64 count followed by the ids). On restore, surviving pending squads
and members must agree with the landing owner, the deployed company prefix and pending control state.
Casualties can leave gaps in the roster. Departure retains the transport without pending claims.

Version 14 saves the locomotion profile start-clock flag and start-clip tick count.
Version 15 retains each walking formation's centre path, surviving member slots, per-member path-node to centre-segment correspondence (`centre_segments`) and monotonic centre-segment progress. Deviances and speed caps are
derived from committed movement state and are recomputed, not saved.

Version 16 (land garrisons) follows version 15. It appends the garrison records after the walking formations: an ascending map from entrant squad id
to its record (host id and type, chosen bone, slot cost, phase, whether the host takes its occupants down with it, fade
frames left, the host's last position and heading). A record in the moving or fading phase belongs to a live squad that is
walking into the host. A record in the inside or waiting-exit phase belongs to a squad that is neither live nor in movement:
it also carries the detached squad record and members, the squad's path request and held target, and the whole live rows of
the squad and its members (the full live-unit field list, so health and weapon state survive). The members are nested on
the host as carried objects in the child state. A restore refuses a record whose host is not a live garrison host of that
type, whose entrant breaks the category or slot-cost rules, whose hidden identities are live or disagree with the content
bindings, whose host is over capacity, or whose host's carried objects disagree with the records.

Version 17 (land free garrison) ends each landing record with one flag byte: the company was landed from a pending free-garrison entry, so its
members join the player's free garrison when it finalizes. The free garrison itself (registered objects, refill timer and pending list) is part of the
common tactical state, not of this section.

Version 18 (Force disabling) appends the Force disabling stamps after the garrison records: an ascending map from a unit id to the tick a carrier's scan last reached it.

Version 19 (land ability motion, WLAB-16/17) appends the ability motion records after the stamps: an ascending map from a unit id to its locomotor in use (0 primary, 1 secondary), its deploy phase (0 stowed, 1 deployed), a pending-jump flag and the jump point (zero without a pending jump). A record is never the default one; a restore refuses a record for the invalid id, a default record, a locomotor or phase out of range, or a point with no jump pending.

Version 20 (land projectile index, WLAB-19/71) ends each ability motion record with one byte: the unit's current projectile index (0 the first projectile type, 1 the second; SWAP_WEAPONS and the permanent weapon swap move it). A record is the default one only when that byte is 0 too. A restore also refuses an index above 1, and an index of 1 when the content has no type with more than one projectile type. A version 19 land section is refused (no upgrade path before 1.0).

Version 21 (land jump flight, WLAB-16) replaces the pending-jump flag of each ability motion record by the jump phase byte (0 none, 1 waiting for the lift-off, 2 flying, 3 coming down) and ends the record with the frames waited (u32), the planar speed (fixed) and the flying body's position (three fixed). The point is kept only in phase 1, the frames only in phase 1, the speed and the position only in phases 2 and 3; a restore refuses a phase above 3 or a value kept outside its phase. A version 20 land section is refused (no upgrade path before 1.0).

Version 18 (land Force disabling, WLAB-08) appends the Force disabling stamps after the garrison records: an ascending map from a unit id to the tick of the
last carrier scan that reached it (u64 count, then id and tick per entry). A restore refuses a stamp for the invalid id, a stamp later than the saved tick,
and any stamp when the content has no Force-disabling carrier. A unit killed after the scan keeps its stamp until the next scan drops it, so the roster is not compared.
A version 18 land section is refused (no upgrade path before 1.0). A map in the section (the stamps, the ability motion records) must be strictly ascending by unit id: the state reader refuses an out-of-order or duplicate key.

Land tactical checkpoints add an optional `land-state` section; space checkpoints
omit it entirely. A land reader requires it alongside child-state and never
reconstructs a missing land section by replaying. The section begins with its
u16 ID/version, the terrain identity, the content-supplied Clear bit and the optional Domination hold, followed
by occupancy sources/revision/changed cells, movement and retained contacts,
the per-squad request ledger, shared combat target/next-scan ledger and in-flight search checkpoints.
The version 11 tail adds the sorted ids of the objects the economy created after setup (a pad's construction site and its
completed child); a restore accepts each only as a live unit that is no member, squad or setup identity, and a pad row's
owner is its own state, so its binding is compared by type. The version 13 tail (legacy EAWR-5894) follows the created-object ids and the pending formation orders (version 12) with the companies on their way down (landing number, owner, company type,
landing point, facing, creation and finalize frame, pool token, issuing seat), the ascending ids of every squad and member a landing created and the
landing counter. A restore accepts a member or squad that is not in the original roster only when its id is in that list, the member is a live unit of a
company member type and its squad is a landed squad. A landing record must name a declared owner and a bound company.
Version 22 replaces the finalize-frame check with phase, timer and deployment checks. Version 13 validates the surviving roster against the original bindings by identity (profile, mask, authored
extents and spacing gap), preserving members through deaths and compacted squad indices. Member slots and each
squad's rear extent are mutable: the rows layout re-maps them when the path heading leaves the last mapped axis
(WLPA-84), so the section also stores each member's hard extents and gap and each squad's mapped axis and mapped flag. Combat health, weapon pulses, live projectiles,
next projectile identity and delayed blast delivery remain in the existing child-state fields;
they are included in the existing partitioned canonical encoding. Terrain/water terminals publish
one projectile-expired event with ground-contact reason 6 at the contact and use the shared blast path.
Earlier land versions are refused; space state and checkpoint formats are unchanged. The explicit
field lists in `src/sim/tactical/land_checkpoint_fields_internal.hpp` use the
same archive primitives and bounds as child-state. Restore checks terrain,
content bindings, object poses and canonical re-encoding before publication.
This payload is also the land-only canonical-state tail. Child-state's format
and all space checkpoint bytes are unchanged.

Versions 2 to 4 retain the LC-83 generic-team dispatch flag and each member's ordinary
and temporary path-node trackers. Shared path nodes remain on the team; trackers
cannot be reconstructed from positions after a turn or collision. The wrapper's
reported position, facing and speed follow the first member in ascending object-ID
order; temporary-route release waits for every member tracker. Version 4 appends each
squad's walk-turning flag (WLPA-80). Version 3 adds the authored collision class (one byte, the
engine-fixed UnitCollisionClass enum) to each member's locomotion profile (WLPA-73).

Version 5 adds each member's own terrain detour (WLPA-69): a short temporary path and its tracker,
owned by the member's locomotor while a terrain contact is installed. The squad route is unchanged.
Versions 1 to 5 are refused.

### Child state (ID 11, version 13)

New tactical saves include both the child log and the required child-state section. The log
retains the setup, input frontier and replay history; the state restores the completed tick
without executing earlier battle ticks. A reader still accepts older child-log-only checkpoints.
An invalid child-state section is refused; it never falls back to re-simulation.

The section uses explicit fixed-width little-endian fields, boolean bytes (0 or 1), u64
container counts, presence bytes for optional values, and strictly ordered map keys. The
field lists in `src/sim/tactical/checkpoint_fields_internal.hpp` and the owning accessors in
`checkpoint_access_internal.hpp` define the current version (`child_state_section_version` in
`include/eawr/checkpoint/tactical.hpp`); a reader requires that exact version. Raw object memory, padding and pointer
values are excluded. A field-order change requires a section-version change after release.
Version 9 adds to each unit's last-seen record of its order's target the unit's own place from that
target (three int64 Q24 raws after the last seen point;
[movement](behaviour/walks/movement.md) WMV-13). Version 10 retains the script fog reveals (V-25). Version 11 stores the campaign squadron a further
battle team belongs to (FL-23, with galaxy section 69). Version 12 adds the damage each unit remembers per attacker, after its damage window and rate
([tactical AI](behaviour/walks/tactical-ai.md) WTA-30), and the point a diverted attack-move would
have reached on its route, whether a squadron is on its way back from a diversion, its wait before
that (last frame, circling point) and the formation it diverts in (frame, founder, place), after the squadron's attack
hardpoint ([fighters](behaviour/space-fighters.md) FT-08, FT-09). Version 13 starts each saved space path search
with its search layout, a u32 ([space movement](behaviour/space-movement.md) PC-06): 2 counts the expansion
cursor over FoC's first two tries as they are; under version 12 the same count ran over a first try cut at
500 expansions, so it names another try and another frontier. A search of another layout is refused with
its layout number. Versions 1 to 12 are refused.
The current field list includes
`AbilityState::stealth_end`, the independent cloak deadline sampled from
Stealth_Duration_Multiplier (WST-03/04). It also retains damage-tracking
counters in `DurabilityState` and the `DurabilityProfile::damage_tracking` flag (WCC-82).
`tests/galactic/checkpoint/generate_fields.py --check` checks every registered struct's
members against its field list and explicitly reasoned derived-state exclusions. The gate
also covers the galactic/campaign field codecs and both direct-import owner lists; runtime
callbacks, separately serialized owners and rebuilt caches have explicit exclusions. Pending
host values accept at most 64 nested lists within the separate 128-frame archive envelope.

State includes allocator and random cursors, submitted-command cursors, live ECS components,
orders and motion paths, durability and ability deadlines, economy queues and ledgers,
squadrons and hangars, projectiles and delayed blast recipients, arrivals, respawns, free
garrisons, collection-tree topology and insertion order, fog anchors and held-cell counts, script fog reveals (V-25),
victory and loss history, manual targeting clocks and source/recipient ledgers. Published
visibility masks, reveal ranges and the derived tractor-target flag are retained from the
actual publication, so reading the snapshot immediately after restore preserves the save
barrier view before the next tick rebuilds derived effects. Other instance flags are rebuilt
from retained components and bound content. The queued
and executed commands are reconstructed from the sealed child log at the saved tick. Each saved submitted-command cursor must equal the sealed log's or lead it only to an already executed tick: a reinforcement whose position search failed advances its issuer's cursor but is never recorded (SAE-10). The script host's routing cursors (section 20, and the campaign child host) follow the same rule: each must be at least the recorded input's and stays inside an executed tick.

Sliced path searches retain their copied collision inputs and deterministic expansion cursor.
Their derived search scratch is reconstructed by running that search to the cursor; this
performs no battle ticks and does not depend on battle age. Host timings, executor and hasher
handles, ECS handles, staging journals, query buffers and other derived caches are excluded.
Content tables are provided by the factory under the saved content identity. Fog dimensions
and component bindings must agree with that content.

The decoder enforces byte, count, nesting and decoded-memory budgets, then validates identities,
content bindings, collection topology and cross-references. The restored canonical state hash
must equal the child log's saved hash, and the full state must re-encode identically before
it can be swapped into the running session. `RestoreWork.resimulated_ticks` is zero on this path.

### Skirmish battle saves: tactical host (ID 20, version 2)

A skirmish battle save (`include/eawr/checkpoint/skirmish.hpp`) is a tactical checkpoint (seats,
child-log, child-state, and land-state for a land battle) plus the required tactical-host
section. The header's `lua_save` identity is the digest of the AI's frozen Lua/XML closure, so
a save loads only where the same scripts and AI data are mounted; `content` binds the unit data
as for every tactical checkpoint.

The section uses the framing of the galactic script host's battle part (section 9's child
host) without the campaign-only timeline, cursors and attribution: a u32 tag = 1, the
completed tick u64, the scheduler save as a length-prefixed string, a u32 native presence
(0 or 1) and, when present, the native AI continuation as length-prefixed bytes, then a u64
count of script commands routed to the next tick (tick, issuer and sequence u64, issuer 0 for
the script engine's own orders such as the AI's credit and some ability orders, in ascending issuer and sequence order, the verb
string, the arguments as one script value list), then a u64 count of routing cursors
(player u32, tick u64, sequence u64) in ascending player order. Counts are bounded by the
bytes left; the decoder refuses trailing bytes and any noncanonical encoding. Version 2 adds the third
word of an object or position handle to the script values.

Loading restores the world from child-state without re-simulating, then restores the host into
a fresh scheduler for the saved battle and binds its engine (the campaign child's order). The
restored host must save back to the same section bytes before the session is returned. A
tactical checkpoint without the section is refused by the skirmish loader; the plain tactical
loader accepts the section and ignores it.

A player saves a local single-player space skirmish from the in-game menu's Save (legacy EAWR-3989): the
simulation thread takes the battle between two ticks (also while the menu pauses it) through
`LiveSession::request_save`, and a disk worker writes it with `platform::write_battle_save` as
`<save folder>/<name>.eawrsave`, the folder and name rules of campaign saves (`--eawr-save-dir`).
Orders held by the live input scheduler for future ticks have not entered the simulation and are not saved.
The file is the skirmish battle save above plus a presentation-hints section (0x8000, version 1)
that only the viewer reads: `apps/viewer/src/skirmish_save_hints.hpp` ("EAWRSKH" v4: the camera, the map's name for the
list, results scoring and the control groups; v3 has no groups, v2 no field of view, v1 no scoring, and all three still
load). It also carries the build-identity section (0x8003): the build that wrote the file.
A refused load names that build and the running one when they differ, or says that the save records none. The causes are
separate: a section or AI record of another version, AI scripts or AI data that differ, and battle settings that differ.
The save list shows such a file as a
skirmish save; the Load list starts it from the front end or replaces the current solo battle.
It also has the mounted mods as an optional mod-list section (ID 12, version 1), which the Load Game screen
shows (legacy EAWR-6624); the tactical loader accepts the section and ignores it. A battle save without one shows no mods.

Saves are not kept across format changes before 1.0. The one committed save,
`tests/skirmish/fixtures/saves/tactical-v2-host.eawr-ckp` (the content-free tactical-v2 battle
through a host without scripts, saved two ticks after its last command), is checked by
`skirmish_save_fixture`: a fresh save must equal it byte for byte, and it must load and continue
with every hash equal on 1 and 8 workers. After a format change it is regenerated with
`skirmish_save_tests --save-fixture <replay> <save> --write`, or from that test's log on a pool
build with `tools/replay/skirmish_save_fixture.py`, and its pin in `tools/publish_scan/config.json`
moves with it. Heavy scene saves for measurements are never committed:
`tools/performance/remake_bench.py run --from-save` makes them per viewer build from the scene
recipe (by default 120 ticks before the scene's measurement window) and keeps them in the ignored `out/`.

## Restore is validate-then-swap

### Galactic composition

`include/eawr/checkpoint/game.hpp` composes the galaxy and the child lifecycle in the
same container. Session, seats, players, planets, fleets, production, conflicts, victory,
scripts, mod-list, tactical-return and galactic-ai are required. Two have their own version:
tactical-return version 1 and galactic-ai version 2. Earlier project section versions are refused.
The players and fleets sections reuse the galaxy's
canonical state bytes. Planets begins with u64-length-prefixed planets and routes
blobs and then the enabled graph/control/observer/economy-corruption payloads.
Version **68** adds the income sources an ownership change withdrew to the income state (WGEP-10).
Version **69** (child state section **11**) stores the campaign squadron a further battle team belongs to (FL-23).
Version **70** adds each production player row's disabled types (WST-40 `DISABLE_BUILDABLE`).
Version **75** adds the named-ability locks to the story state (WST-41 `NEW_POWER_FOR_ALL`, `REMOVE_POWER_FROM_ALL`).
Version **78** adds the running battle's story plots to the story state (WST-35 `STORY_SPACE_TACTICAL`).
Version **79** adds the retreat-disabled players to the story state (WST-43 `DISABLE_RETREAT`).
Version **80** adds the order the income state's modifiers were registered in (WGEP-176).
Version **81** adds a story battle's reinforcement block and fog switch to its world state (WST-42, WST-43).
Version **82** adds the reinforcement blocks and the fog switch to the story state (WST-42 `ENABLE_FOW`, WST-43 `DISABLE_REINFORCEMENTS`).
Version **83** adds the triggering event (sub-plot file and event name) to each holocron goal (WST-68/69).
Version **84** adds each fleet's count of orbital retreats (WST-132), after its raid destination.
Version **85** adds the full-screen movie whose end the story waits for to the story state (WST-73 `START_MOVIE`).
Version **86** adds the space conflicts an orbit recheck outside the step left for the next step, each as its planet and its invader (WST-40 unit rewards).
Version **87** adds the ticks at which each planet's last space and ground battle ended and its owner last changed, and at which each player's last conflict as defender or attacker began (GOL-17).
Version **88** stores every player's collected salvage in the latest battle result, in place of one amount (GHUD-S88), and adds the black-market restriction to each planet's corruption row (WGEP-139 `RESTRICT_BLACK_MARKET`). It also stores the income offer basis once, in the [offer pool](#offer-pool).
Version **89** adds the story rewards and script calls that wait for the next story service to the end of the campaign owner blob, only when any wait (WST-20, WST-31).
Version **90** adds to each galaxy player whether a story's `TUTORIAL_PLAYER` made it the tutorial player (WST-146).
Version **91** adds to each planet's credit siphon its source's type and the type of the transport it came in (WGCH-105), so that a siphon whose source left can still be neutralized.
Version **92** adds to the ability set-up the ascending list of the types with the authored generic-hero mark (WGCH-52); its own version is 15. Its version **16** adds a sabotage ability's own absence and is written only when a set-up authors one (WGCH-70/77); the section stays at 92 and set-up 15 is still read. Its version **17** adds the ascending list of the types that keep generic heroes from siphoning credits (WGCH-39/103) at the end and is written only when that list is not empty; the section stays at 92, and set-ups 15 and 16 are still read.
The auto-resolve rules (legacy EAWR-3148) sit in the recorded setup (replay extension tag 20) and are written only when they are not the default, so the section stays at 92 and earlier saves read as the original solver.
The current galaxy section version is **92** (`galaxy_section_version` in `include/eawr/checkpoint/game.hpp`),
with galactic rules **7**, GC state encoding **27** (domain `eawr-galactic-state-v16`) and galactic replay
format **16**; the per-version notes below say what each version added. Since galaxy section
version **7** the planets DTO ends with always-framed
conditional state-section **18** explicit invasion queue followed by state-section
**19** authoritative AI planet access. Access stores its generation and the complete
ordered planet restriction/local-reveal/invasion table; it is restored before native AI owners.
The invasion queue is rebuilt
from native effect kind **10** in replay tag **16**, then verified against the
saved bytes. Older galaxy section versions are refused. Child section versions
retain their existing ownership; the child-host payload is version **5**.
The seats section retains the existing 16-byte DTO; explicit human sides are also retained
in the canonical galaxy session blob, so the tactical seats format does not change.

Session holds completed tick u64, combined game digest (32 bytes), strategic and tactical
Q24 speeds (two u64 raw values), then u64-length-prefixed canonical galaxy session bytes
and a canonical galactic replay. The replay holds the history window since the history base (below), including every accepted future
command; its final tick is the completed tick or one after the last accepted command/conflict entry,
whichever is later. The header frontier key is the later of the base's last sealed command and the
window's last command, and the frontier input digest is the chain described under "Bounded history". Section 17 restores per-seat submission
cursors and the pending input queue directly. Finally, a u32 count precedes internal load
prologues, each with tick u64, seat u32, sequence u64 and a u64-length-prefixed payload
of the typed post-load command. These prologues execute at the barrier before player input
and do not consume a submission cursor or advance time.

Seats admitted into a loaded multiplayer save, departed seats taken back by a joining player, and saved human seats that no player holds at load (legacy EAWR-7869, EAWR-7876, EAWR-8890), are recorded as further load prologues. They are not in the list above: when a save holds any, a tail follows the timeline fields of the session section, with a u32 count (at most twenty-four) and rows of tick u64, seat u32 (the new seat, or the departed seat taken back), sequence u64, session opcode u16 (19 admit a seat, 12 take a departed seat back, 11 leave: an unclaimed saved human seat departs) and a u64-length-prefixed payload (admit: three u32, faction, lobby slot, human side; take back and leave: empty). A save that admitted no seat has no tail, so its bytes are unchanged. On load the rows merge back into the prologue list by tick.

Conflicts holds a u32 count, then entry tick u64 and a u64-length-prefixed conflict record
for each entry. The record stores the stable IDs, force order/roles, effective battle seats,
mission flags/context and ordinary tactical replay setup, including its existing first-free
entity ID header extension. A staged entry remains future work after restore. A running
child additionally supplies child-log and the required raw tactical child-state section. Production
contains the canonical production, census and income state; victory contains its canonical state.
Galaxy section version **18** retains tactical built-object records (original type, position, enable level and owner) and includes the distinct story-forced victory kind
(WGS-173) in installed, queued and pending conditions. After world reconstruction,
the validated saved monitor is hydrated before restoring script-host world hashes;
waits, queued tests, pending identity, suppression, countdown and once-only maturity
state are retained without invoking reward callbacks or registration notices. Story
plot XML execution remains a separate provider seam.
Galaxy section version **17** uses victory payload encoding **2**. Player metadata
includes the exact authored first leader-unit and direct planet-leader type IDs;
leader rows retain an active unit or defeated return object ID as well as company,
current unit name, death/deletion flags and final-blow player. Sparse actor lifecycle
writes maintain active rows; the hero-return owner supplies scheduled rows only at
scheduling/retirement boundaries (WGS-23/24, WGCH-76). Saves restore both the monitor
projection and return records without inferring a kill from disappearance or replaying
the defeat callback. Older payload encodings are refused.
Mod-list version 1 contains the bounded `eawr::mods` description encoding: u8 codec version 3,
u8 completeness, u32 count, then ordered entries with key kind, u32-length UTF-8 key and name,
optional authored version, optional 32-byte content checksum and optional 32-byte digest of the mod's
file paths and sizes (absent in codec version 2, which still loads). Unknown or manual identities
carry no key; incomplete metadata is distinct from a known empty chain. Strings, counts, flags,
keys and lengths are validated by the description codec. The header mod-list digest is reserved
zero; descriptions supply notes and do not relax content or state compatibility checks. Scripts use the
optional host payload described below. The conflict record retains force role, galactic and tactical
type IDs, carrier identity, structure markers and returned upgrades before its tactical setup.
Galaxy section version **58** adds two flag bytes after the corruption request: the conflict planet's superweapon
gate facts (the planet type allows destruction, the planet is already destroyed), read at entry. They are not part of the
conflict digest, so no state hash or replay changes; older galaxy sections are refused.

With GC conflict admission enabled, the conflicts section has an optional tail:
u32 admission count, then per admission entry tick u64, u64-length-prefixed conflict
record, route u8 (0 instant auto, 1 dialog auto, 2 vote, 3 pending tactical, 4 tactical),
forced-tactical u8 and overrun u8 (both 0/1). Tail presence enables the ordered
conflict service context, including a zero count before the first arrival.
GFD-26/GFSC-18 retain the parent frame when arbitration acquires a pause; a due
fiscal window still advances once, and the final active mode/pause predicate
controls timer advancement. Entries follow commit order, with nondecreasing
ticks and unique conflict IDs.
The admission history retains the shared entity range and the original selections;
section 17 directly restores announced, waiting and active entries, player choices and
the conflict-owned nested pause at the saved barrier. A selected child is restored directly;
the ordinary FT-08 selected-entry history is retained for its child checkpoint checks.
Pure content, vote/gate and auto-resolve services are reinstalled by the loader.
No wall-clock elapsed time is inferred from a saved logical tick (WGM-47).

Galaxy section version **32** imports the complete owner barrier into a private session,
then compares the header, every authoritative section, combined digest and pacing speeds before swap.
Content, script factories, child configuration and battle-result services are supplied by
the caller from pinned content. Unsupported or inconsistent service state fails the comparison.
The retained recording validates content identities, sealed input and historical queries;
ordinary loading does not execute its historical commands or service earlier battles.
The caller-selected saved-tick bound (default one million ticks) and 1 GiB container limit
remain. `RestoreWork` reports **zero re-simulated ticks** and bytes decoded. Active and staged
children restore their private world/script owners directly, using the existing tactical state
codec. Runtime callbacks, registry handles, graph indexes and publication caches are rebuilt;
no process pointers enter the payload. Ordered sparse calendars and pending native work retain
their saved frontier. The auto-resolve presentation ring remains intentionally transient.
Stateful auto-resolve adapters supply their bounded owner codec through the session's
checkpoint services. The stock adapter restores its frozen strength/roster, round result,
progress, originating random tick and draw cursor; it does not initiate another round.
A save with an initiated opaque solver and no state writer, or a load without its reader,
is refused before publication. The aggregate solver owner remains deliberately outside
`GameSession::state_sha256`; its integrity coverage is the byte-identical canonical recapture
on load and continued owner-byte comparisons alongside the session hash.

The galaxy world clock equals the session clock without an active child. During a tactical
child it deliberately lags: galaxy services are frozen until ordinary battle return rebases
the shared frontier. The `child_roundtrip` contract saves and restores this lag on 1/2/4/8
workers. Child timeline ticks cannot precede the recorded selected-entry barrier or the
local completed child tick, and cannot exceed the shared session barrier. Child killer attribution accepts zero, a setup player, or one of
three values for a unit that left without a final blow: 2^32-1 for a script despawn, 2^32-2 for a unit whose galactic object
stays and 2^32-3 for one that hyperspaced away with its galactic link, whose galactic object is lost (TL-22). An older save
has no 2^32-3; its 2^32-2 still returns the unit as a survivor.
Parent child-command cursors count attempts, including refusals; hosted script command keys
have independent routing cursors. Direct import validates setup players and bounds the sum
of parent cursors by executed envelopes addressed to the saved conflict. This is a deliberate
weaker bound than historical replay equality, since current battle-seat roles cannot identify
all historical issuers. It never derives these cursors from tactical-log maxima.

### Bounded history (galaxy v34)

A save keeps the history since the previous save or load, not since the campaign started. The session section
carries, right after the replay bytes, the **history base**: the boundary tick u64, the chained input digest
(32 bytes), a presence byte and the key (tick u64, seat u32, sequence u64) of the last command sealed through the
boundary, the count of session-level commands and of native journal entries dropped before it (u64 each), and a
u64-counted, ascending list of (conflict u64, dropped tactical envelopes u64) for conflicts still unfinished at the
boundary. The galaxy owner archives the same base, and the world archives its own dropped counts. Counts keep
the command limits and the absolute native sequence exactly as in an unbounded session; the replay bytes number the
window's journal from 1, so the replay format and the live replay file are unchanged.

The window is the executed and pending commands, the applied native journal, load prologues and unfinished
conflict/admission entries from the boundary on. The frontier digest is `sha256(previous digest || replay window
bytes)`, starting from 32 zero bytes at a new game. It is never a digest of the window alone, so two histories that
differ anywhere earlier cannot end on one frontier. The key keeps the header's flag semantics: the frontier is present
once any command was sealed.

A boundary is created by every accepted SaveRequest (on every peer, whether or not it writes the file) and by every
load. The base moves at the start of the next step, so a capture or recapture right after either still sees the window
the save was written with, and a load recaptures its own bytes. A save that is not at a SaveRequest barrier does not
move the base. When the base moves, the session drops its executed commands and applied journal, load prologues and
the selections of finished conflicts before the boundary. An auto-resolve return still reads its admission until applied,
so those entries stay until then.

### Story plot state (galaxy v35)

The campaign owner blob requires format 9; older owner blobs are refused. Format 9 (WST-45) adds no field: a galactic plot's `VICTORY` and `ENABLE_VICTORY` now act on the saved victory monitor, and a save from before that lost them when they fired, so its campaign could not end. Format 7 (legacy EAWR-236): each objective stores its suggestion as a Boolean and the owner's objective list is followed by the objective numbering counter, i64. Format 8 (story intake, 2026-12-01): the story state below always carries, after the flag table, the Lua event edits (WST-56), the TRIGGER_AI flags, the event counters (WST-32/34/35) and the speech queue (the last issued line id u64, kill count u64, then each line's id u64, owning player and name; WST-110), with one optional tail after the goals, present only when a trigger's reward or script call waits for the next story service (`story::Waiting`: the waiting rewards, the script calls, then the order counter, reward places and event turns that keep the rewards in the original's order, WST-20); and the owner scalar fields end with the pending story battle (optional: planet, invader, defender, map, plot, option bytes; WST-50), the skipped battle-end flag (WST-114) and the pending land mission (optional: request u64, planet, invader, defender, attacker faction, plot; WST-123). A save without story plots must have those three empty. After the auto-resolve resolver bytes it ends with an optional story state
(presence byte, then): the started flag, the story clock (Q24), the trigger sequence (u64), the sub-plots in table order
(name, owning player, active flag, then every event by name with its triggered, active and disabled flags, start time,
elapsed accumulator and last-seen time, tech-level primed flag and inactivity stamp) and the flag table (name to i64, names
upper-case, ascending). The plot definitions are never saved: a load installs the same plots from the campaign data first and
the saved state must match them name for name (a renamed sub-plot or event, or a save with plots loaded into a session without
them, is refused). WST-60..62. The owner scalar fields end with the story callback sequence (u64), after the
summary conflict. It travels with the story scheduler's pending calls so subsequent callbacks cannot reuse their keys.
The immutable story script content is rebound from campaign setup on load, alongside the plot definitions.

GCMP-06 uses galaxy section version **41**, state encoding **9**, and campaign owner format **4**.
GREF-24..26 History archives add authoritative state section 22 and use galaxy section version **42** and state encoding **10**; older data is refused. The per-viewer History a view snapshot publishes stays out of the canonical snapshot bytes (schema 6), like observations: the archive reaches the state hash through section 22.
Immediately after the session history base, a u8 presence flag carries the optional multiplayer
battle-vote timeout (u64 session ticks). The owner archives that timeout and the optional vote-start
tick next to its ordered side-vote map. The pending-state digest includes the timeout, start and
current session tick, so a paused strategic clock does not hide countdown progress. Restore binds
the vote service before importing the saved barrier; it does not restart the timer. No command was
added: explicit choices retain session opcode 8 and the existing command/replay tag.

Old galaxy section versions are refused with `EAWR-CKP-0102`, naming the found and expected version.

The development replay oracle takes the save that the window starts at as its base: it imports that save's world and
owner state, then replays only the window on top of it. A save from a new game needs no base.

The current-format replay loader is exposed only as a development equality oracle. The
checkpoint contracts compare its hash and canonical world components with independent direct
loads on 1/2/4/8 workers and continue for 90 ticks. Production loads always use direct import.

A live child appends an optional presence-marked host payload to galaxy scripts section 9 v5;
without a child this section's bytes remain unchanged. The tail begins with u32 child-host version **5**, the
child mode timeline value u32 (0..5) and the parent tick u64 at which that timeline was last serviced (it lags
the parent across save-only and paused barriers and is restored, never derived from the parent clock), then the child
completed tick u64 and a u64-length-prefixed scheduler save. Next are u32 native presence
(0 or 1) and, when present, u64 length plus native bytes, then four u64-counted collections:
pending script commands (tick/issuer/sequence u64, length-framed verb and the existing script
value-list encoding); routing cursors (player u32, accepted tick and next sequence u64);
battle-envelope cursors (player u32, sequence u64); and death attribution (object u64, player
u32). These retain sleeping Lua graphs, orders waiting for the next tick, controller cursors
and final-blow attribution. Pure translators/engines are reinstalled by the caller. A native
payload remains unclaimed until the engine validates and restores it; hash, save and gameplay
refuse while it is unclaimed. A stateful engine cannot be installed fresh on a nonzero saved
barrier without its payload. Child
flag, host, log and state must participate together; the conflict identity, effective seat
assignment and entry/barrier clocks are checked before restoration (WGS-44/62/65/66).

The tactical AI payload, in standalone or campaign sessions, freezes the exact Lua/XML/type/selection closure and immutable world
content identity. Its engine archive retains system clocks, allocation cursors, targets,
goals and selected templates, potential/running plans, taskforces, build tasks, blocks,
reservations, learning histories, threats, pending events/orders, wallet deltas and synchronized
RNG. Tactical attack positioning retains each unit's issuing plan instance, next service
deadline and retained attack target. A departed plan's issuing identity persists until
flag-off or unit loss; a lost unit's row awaits the next positioning service for cleanup.
The threat grid retains its tracked-object deadlines, entries and per-cell insertion
order; recreating it from current positions would change the next decision. Producer/query
caches and diagnostic timelines are rebuilt or discarded. Restore validates the rebuilt
configuration, player/goal/plan/taskforce/block references, live Lua plan instances, framing and
canonical map order before publishing. An exited plan awaits owner cleanup after its Lua
instance is removed. Restore services no gameplay (WGS-66).

Tactical sessions with a goals owner publish this payload in both standalone and campaign modes
(GFS-A24). Any tactical session with an
authoritative scoring provider or a used suspension gate also publishes it, including skirmish,
MP and freestore-only sessions. Goal-free sessions without these providers retain their Lua-only contract.
The tactical-host-v4 envelope retains the gate, scoring-provider continuation, freestore hold clock and the blocks of the
scripts' object orders (foc-tactical-ai.md TL-28: block ID, object and its owner, target and its owner, the tick of the
order, the order stamps before and after it, and the tick it ended), so a session with such a block publishes it too.
When a goals owner is present, its `eawr-tactical-ai-v16` inventory additionally retains the goal engine's enabled service clock
and whether its first staggered deadlines have been seeded, plus the proposal-block holders
owned by each goal. It also retains each AI player's synchronized stream (GFS-A24). Only in a battle with a human player whom the campaign assigns an AI player type, the enemy chosen for each such player follows the order locks (PE-06: a row count, then player, whether there is an enemy, and the enemy); a save made when the campaign assigned the types to other human players is refused, and every other battle has no such rows. The threat grid also retains each session player's per-cell last fully-fogged frames and the setup station limit (PE-25, PG-03); its previous fog rows are derived and are re-recorded from the restored tick. The immutable
controller configuration includes its authored goal-set extension. Pending holds survive restore.
Older native envelopes are rejected; pre-release saves have no compatibility guarantee.
The child's script digest composes the Lua digest and SHA-256 of these native bytes with
`eawr-tactical-host-v2`. The native closure configuration digest is cached once; runtime
serialization remains a full prepared-barrier inventory, with no incremental performance
claim. Parent galactic goal components use `eawr-galactic-goals-v4` to include explicit selected
template identity, complete immutable template/constants configuration and all eight learning
tables. The shared tactical engine inventory uses `eawr-tactical-ai-v16` (v16 adds, only in a battle with a human player whom the campaign assigns an AI player type, that player's chosen enemy, PE-06; v15 adds each tactical player's chosen enemy, PE-06: whether the choice is made and the player chosen, if any; v14 adds, only for a side the mission plot can switch to an AI player, whether its goal budget is still to be computed at its first turn, WGS-136; v13 adds the rotation at which each object's threat zones were last built, PG-03; it was first written under the v11 tag, and v12 belongs to another change; v11 adds each player's locked units, WTA-24: unit, commit frame, whether the locked order is bound and its issue tick); restore retains
outcomes, expiries, cumulative counters and synchronized RNG without reevaluating them.

Exact runtime/resync restoration preserves nested pause counts and emits no load prologue.
Player loads explicitly normalize pause to zero in idle galaxy mode, or one for a paused child or pending battle dialog
(WGS-43). A single-player zero-depth load takes the normal resume route (WGS-61). The first
typed prologue records pending child/queued-conflict context, reserved-autosave presentation
recovery (WGS-63/64) and whether the load turns the fog of war on again (WST-42; bit 1 of the autosave byte, so other loads keep their bytes); the existing conflict-entry route activates saved context, without
replaying wall-clock elapsed time. Presentation consumes those flags and the unhashed hints;
land-invasion/cinematic services are not implemented by this composition.

Tactical-return section 13 begins with the return owner's u64-length-framed canonical state,
then a u8 presence flag for the latest result. A present result has two u64-length-framed blobs:
the complete conflict context and complete battle result. The latter retains force dispositions,
final-blow and hero attribution, credits, upgrades, casualties, invasion offers, the collected
salvage (u32 count, then player u32 and amount i64 each, ascending player ID),
tactical frames and reserved health data. Its conflict ID must equal the context ID. Counts,
flags, trailing bytes and canonical re-encoding are checked before installation.

Galactic-ai section 14 begins with u64 completed synchronization tick, u64 parent mode frame
and a u8 native-state presence flag. The clocks must equal the whole-game header. An absent
contributor has no trailing bytes; a present contributor has the canonical native envelope:
u32-length-framed ASCII domain `eawr-galactic-ai-native`, u32 version 2, u64 component count,
then components in strictly increasing ASCII key order. Each component has a u32-length-framed
key and u64-length-framed nonempty payload. Keys are at most 128 ASCII letters, digits,
underscores, hyphens, dots or slashes. There are at most 64 components and 32 MiB of envelope
bytes. Each component owns its domain, version, typed validation and restore fixups.

The funding component domain is `eawr-galactic-ai-funding`, framed in the same way, followed
by u32 version 5, signed Q24 constructor income (required zero), u32 global retained
timeline (0..5), and u64 player count. Constructor fields are present even when
no player ledger has initialized. Players, categories, live goals and dead goals use
ascending numeric IDs and u64 counts. Player/category IDs and signed priorities use 32 bits;
goal IDs use 64 bits. All `Fixed` balances preserve signed raw Q24 words as little-endian
64-bit interchange values. Optional evaluated weights and flags use validated u8 presence
or Boolean values. The payload includes every category priority/share/balance, every live goal unallocated/completion/time field
and dead marked obligation, dead budget, the last interval and global last-service
income rate per player, equation-change flag, and the tactical
switch/saved/extra-release balance. Semantic player/category/goal validation belongs to the
live funding owner; the codec rejects noncanonical ordering, duplicates, lengths and flags.

Native adapters install after world, child, Lua and tactical-return reconstruction, before
digest verification and canonical recapture. They restore saved deadlines and references
without fresh initialization or listener replay. A missing contributor, rejected component
or mismatched recapture refuses the replacement owner. The game hash composes the native
contributor's lowercase canonical SHA-256 digest with the existing game digest under
`eawr-game-native-ai-v1`; contributors may cache their digest between unchanged barriers.
The tactical returned notice runs after world reconciliation with the committed result in its payload,
before latest_result and latest_context are assigned. A listener querying those session
accessors during the notice sees the previous publication; it must use the notice payload.
The completed checkpoint and live frame include the newly retained result after the notice.

Actual child activation and committed tactical/auto-resolve returns notify retained listeners;
listeners do not decide outcomes or service the frozen parent. Tactical-credit account mutation
and the composed installed opponent remain consumers of this hook, rather than codec behavior.

Lifecycle, perception and execution components remain supplied by their respective adapters.
The `GALACTIC_PERCEPTION` component uses domain `eawr-galactic-perception` and u32
version **6**. After cache, visibility, story-flag and hint sections, it stores a
u64 space-conflict stamp count followed by rows sorted by `(player, planet)`:
u32 player, u64 planet and u64 last completed space-conflict synchronization frame.
Absence means no space conflict has completed for that evaluator and planet.
An owner-change stamp section of the same layout follows (WGA-513): u32 player,
u64 planet and the u64 synchronization frame of the planet's last change of owner.
Absence means the planet has not changed owner. Galaxy section version 65 added it.
A ground-conflict stamp section of the same layout follows (WGA-518), then a u64 count of
conflict-role rows sorted by `(player, role)`: u32 player, u32 role (0 space defender,
1 space attacker, 2 ground defender, 3 ground attacker) and the u64 synchronization frame
at which that player's last conflict in that role began (WGA-517). Absence means never.
Galaxy section version 73 added both.
The length-framed markup payload follows these sections. Restore rejects duplicate
identities, unknown player/planet references and frames beyond the rebound
synchronization clock. Older component versions are refused (GGL-02).
Execution persists its original node order, initialized maximum distance, route deadline and
freestore reservations; its route matrix is derived and rebuilt after perception/world rebind
(WGA-139). Goal/plan runtime state and active tactical AI must contribute their own native state
when composed; Lua graphs alone do not serialize those engines (WGA-56).

Since payload version 9 the `galactic-production` component's purchase rows additionally
retain producing planet, requested type, channel, task-finished and salvage flags independently
of produced outer result. Each retained movement row ends with a u64 freestore selected-actor
identity (zero for ordinary plan/TaskForce requests). Registered freestore rows require a unique
saved actor with its tracked-block fact; completed rows retain that association until native
unit service retires them. After purchases and retained movement rows it carries a u64 silent
unbound-movement-refusal counter, a u64 byte length and the qualified freestore payload. That payload
starts with u64 version 3, then the actor count and ascending identity rows. Each row contains
22 u64 words and one byte: identity, original type, current owner, containing planet, semantic kind,
transport, transit, direct planet parent, optional safety (0 unknown, 1 false, 2 true), current
type, immediate parent, parent-is-planet, current-type member, hero, AI-usability, dead,
deleting, death clone, qualified, enroute, tracked movement and unit AI, then the ground preference as a byte. Boolean words are exactly
0 or 1. The player stores follow in ascending player order, with sorted retained member IDs,
sorted object-to-potential-plan reservations, and ordered pending added callbacks, each with
a u64 count. Derived immutable pool publications and change revisions are excluded.

Freestore movement retains its player, fleet, destination and listener flags separately from
ordinary movement policy (WGA-385..389). Its stock threat threshold is constructor-zero and
is not archived. The packed execution predecessor matrix is derived alongside scalar rows,
rebuilt after load from the saved execution inputs, and never serialized or refreshed by a
movement poll. Missing matrix publication remains unavailable.

Restore validates the complete framed tail before replacing any native owner. Nonempty actor
inventories also require the reconstructed content/lifecycle/reservation validator. Publication
after native production restore reads these retained facts, without applying constructor
defaults, rebuilding membership, emitting added callbacks or remapping saved IDs. WGA-300..316
keeps actor flags, membership, reservations and Lua callback state distinct; changing a raw
flag alone does not reconstruct the pool.

### Live player save transport

The live owner captures at the completed boundary after the canonical save request. A recorded
save-only child control barrier advances the parent frontier without servicing the child world
or Lua. The initiated slot alone is written by the local disk worker; requested, captured,
completed, rejected and failed are separate outcomes. Completed means the staged file was closed
and published successfully. The player menu reports success only for that outcome.

Optional section 0x8001 uses version 3 (version 4 when the blobs are in the pooled recording form, see Offer pool) and carries two u32-length-framed galactic replay blobs:
deferred live orders and exact future envelopes. Untimed orders are pinned to the saved frontier;
their submission sequences are allocated only when admitted. The order blob's sequence is its
original queue index plus one. Envelope keys remain exact. Both blobs must share the checkpoint's
seed, campaign and content identities. Empty queues omit the section. These local transport bytes
are excluded from simulation hashing and covered by the container integrity digest. A version 4 section reads its blobs
against the container's own offer pool, so the setup's offer tables are not repeated in them.

Optional section 0x8002 (legacy EAWR-3035) uses version 3: four u32-length-framed byte strings (authored
campaign entry name, its `Campaign_Set`, the saving seat's faction name, the setup difficulty name),
then the u32 saving seat, a u8 multiplayer flag (0 or 1) and a u8 custom flag (0 or 1). A custom start adds its credits,
starting and maximum technology (i64 each) and a u8 hero flag. Version 3 ends with a u32 count of player names, each a u32
player ID in ascending order and a u32-length-framed name; version 2, without them, still loads. Names are copied from the loaded data
as authored, so mod campaigns and factions round-trip unchanged. A session prepared from an authored
campaign writes it with every save, and a restored session keeps writing it; synthetic galaxies omit
it. Listing decodes it without a restore and publishes it as `LiveSaveSlot::campaign`; a malformed
section lists as the slot's diagnostic. It is a preparation input only: `prepare_load` still checks
every header identity, so a renamed campaign or faction fails there, not silently.
Version 2 adds the custom startup values, version 3 the player names at the end. Version 4 is version 3 with one u8 after the
custom hero flag, the auto-resolve option (0, Always); it is written only for a campaign started with that option, so other saves
stay version 3, and version 4 without custom values or with another option is refused.
Version 5 is version 3 with the auto-resolve option (0 Always or 2 Ask) after the hero flag when there are custom values, and one
more byte at the end, always 1. It is written only for a save that one player makes after a multiplayer match ended on a lost
connection (legacy EAWR-8876): the other players did not agree to that save. It still carries the multiplayer flag, so it is listed in
the multiplayer room's load list, with a "THIS PC ONLY" mark, and not in the single-player list. Versions 2 to 5 are read.

Optional section 0x8004 (legacy EAWR-9796) is the seating record. The seat table (sections 2 and 19) already says which logical seat belongs to
which faction and whether it is active; the record adds who sat there, by the lobby display name, so loading the save in a room
seats each returning player on their own saved seat whatever the order they join in. It is written with every save of a multiplayer
game; a seat nobody in the room holds keeps the name an earlier save recorded for it. It is a hint for the lobby's first seat
assignment only: a missing, unreadable, truncated or newer-version record reads as no names and never refuses a load, and a save
made before the section existed loads unchanged. The host can still pick any seat in the room, and an assignment that does not fit the
save (another player count, a seat two players hold, a faction the save cannot take) is fitted again by the lobby, never refused.

Optional section 0x8005 is the name record (`include/eawr/checkpoint/name_record.hpp`). A galaxy save stores types, planets, routes,
factions and some abilities as numbers that follow from the installed files, so other files give the same number another meaning. The
record says which name each number had when the save was written. Version 1, all integers little-endian, every text as u32 length and bytes:

1. u32 count of class names, then the names in ascending order;
2. u32 count of types, then per type: u64 type number, u8 use (1 bound by the campaign, 2 campaign planet, 3 known to scripts only), u32
   index into the class names, 8 bytes fingerprint, name. The fingerprint is the start of the SHA-256 over the type's class and effective
   XML values; it is zero, with an empty class, for a type that does not resolve;
3. u32 count of planets, then u64 ID and name; the same for routes;
4. u32 count of factions, then u32 player, u32 faction and name;
5. u32 count of numbered abilities, then u8 kind, u64 number, type name and ability name. Kind 1 is a control ability by its position among
   the type's admitted ones, kind 2 an income block by its authored position, kind 3 a spy by its authored position plus one;
6. u32 count of scripts, then u8 hosts (bit 0 AI, bit 1 story, bit 2 object scripts), the 32-byte program digest and the path.

Rows are in strictly ascending order of their number (abilities: type name, kind, number; scripts: path). The writer writes no record
rather than one in which a number has two names (ledger code `EAWR-SAVE-0106`). The record changes nothing about loading: a build
that does not know the section skips it, a save without it loads as before, and a damaged one refuses nothing. The names are collected
when the campaign is prepared; classes, fingerprints and checksums are worked out once, on the disk thread of the first save.

Optional section 0x8006 is the script text record (`include/eawr/checkpoint/script_text_record.hpp`). A script that runs in a saved
campaign belongs to the text it was started from. The record keeps that text, so that a later version can let a running script finish
after a mod update changed its file. Version 1, all integers little-endian, every text as u32 length and bytes: u32 count of scripts,
then per script in strictly ascending order of the path:

1. u8 hosts (bit 1 story, which includes the scoring script, bit 2 object scripts), u8 origin, the 32-byte program digest, the path;
2. for origin 1 only: u32 index of its text. Texts are numbered in the order they first appear; the text itself follows the index when it
   is a new one, so scripts with equal texts share one.

| Origin | Meaning |
|---|---|
| 1 stored | the text is in the record |
| 2 original game | the winning file is one of the base game or the expansion and no submod patch changed it, or a mod's file is the same program as the game's own file at that path. Its text is never stored |
| 3 too large | the text is over 1 MiB, or all distinct texts together would be over 16 MiB (before compression, in path order). A text is never cut |
| 4 compiled | compiled code outside the game's own archives, which no host runs |

The rows are every script the story and object hosts can load, so the texts and the installed game together give the checksum the saved
script state has over its scripts. AI scripts have no row: the AI plans anew after a mod update. A reader refuses compiled code as a text
and texts over the limits. Compatibility is that of the name record: a build that does not know the section skips it, a save without it
loads as before, and a damaged one refuses nothing. One of the two records is written without the other when only one can be made; a missing
record or a script over a limit is ledger code `EAWR-SAVE-0107`. The record is made once, on the disk thread of the first save.

Slots use bounded ASCII names without paths or leading/trailing spaces. Symlink slots are refused.
Listing is bounded to 1024 files; reads and captures retain the 1 GiB container limit. Listing and
load preparation run away from the presentation frame, and load validates a fresh owner before
replacing the old one. Its first publication is the saved galaxy or child frontier. A retained
child exposes its snapshot, fog and feed immediately, then waits for its prepared scene's readiness
handshake before resuming or reporting load success. Presentation hints retain selection,
summary acknowledgement and once-only briefing completion independently of simulation state.
The viewer's hint payload is `EAWRUIS` and version byte 8, four u64 values (returned and automatic summary conflict,
selected planet, briefing conflict), a u8 briefing-done flag, a u32 count of fleet positions with a u64 fleet ID and
an i64 index each, the automatic summary as a u32 byte count and bytes, then a u8 that is 1 when a battle view follows.
After the optional battle view come the saving seat (u32), its production tab (u8, 0 for ground or 1 for space),
and last the script-set state of the dialog shells (SGC-19 in `docs/behaviour/story-gui-calls.md`): a u32 count of calls (name,
u32 parameter count, parameters) and a u32 count of selected buttons; every text is a u32 size and its bytes.
Only the saving seat restores its tab. Other seats and versions 5 through 7 start on ground. A planet without a
surface still forces space. Version 7 omits the seat and tab. Version 6 also omits the dialog-shell state and
version 5 ends before the battle-view byte. All three still load
(`apps/viewer/src/galactic/galactic_save_hints.hpp`). A payload of another version or shape restores no hints.
A viewer supporting only through version 7 loads the campaign but ignores the entire version 8 hint payload.

#### Battle view hints

Skirmish and campaign saves share one block for the battle on screen, `apps/viewer/src/battle_view_hints.hpp` (rules
BVS-01 to BVS-04 in [battle selection](behaviour/foc-battle-selection.md#control-groups-and-camera-in-a-save)):

- camera: six binary32 bit patterns as u32 (render target x, y, z, zoom, yaw and field of view in degrees);
- control groups: ten times a u32 member count and that many u64 entity IDs, key 0 first.

A campaign save writes it only while the saving seat shows a battle: the conflict ID (u64), the seat (u32), a u8 that is
1 when the camera follows, the camera, the groups. A load gives it to the first battle shown afterwards, and only when
conflict and seat are the saved ones. Unreadable hints never refuse a load; the battle then opens with its normal view.
The section is outside the state hash.

`galactic_live_save_roundtrip` checks
these live boundaries, future inputs, continuations and refusal preservation on 1/2/4/8 workers.

Save requests use the existing session save-request opcode. Quick/autosave requests are
refused with multiple human seats (WGS-33); the ordinary event route remains available.
Inactive/nonhuman issuers and paused or queued-local-conflict prebattle requests are refused.
Save callbacks are published in `GameTick.save_events` at the ordered command boundary, before
the child activation/step, and remain available after snapshot publication. An accepted event keeps
the same slot on all peers; `local_save_slot` returns it only for the initiating local seat,
and -1 for everyone else (WGS-34). The prebattle callback is a service boundary before invasion
mutation; invasion-specific filtering and space-autosave trigger registration remain the
walk's unverified admission gap (WGS-35, WGS-U04).

`galactic_game_checkpoint_contracts` restores at three barriers of every tracked GC replay
on 1/2/4/8 workers, continues with scrambled storage, covers a staged/live synthetic child,
and compares uninterrupted whole-game and tactical hashes at six scripted child barriers.
A rejecting tactical executor proves an active child's past ticks are never run during load.
The suite also covers
player-load prologue re-save, future cursor restoration, and validate-then-swap refusals for
damaged/truncated/oversize/wrong-identity saves and rehashed inconsistent sections.

Everything is decoded and checked into a new inactive session first: bounds, magic, version,
flags, payload length and digest, section framing and order, identities, then each section and the
cross-references (the header's seed, content, completed tick and frontier against the battle's
setup and commands, every seat's player in the battle). Only a completely validated session is
swapped in (`restore_tactical_checkpoint`); any defect leaves the running session untouched and
returns a diagnostic naming the section.

## Excluded from the checkpoint

Derived data is rebuilt from pinned content, never saved. For a legacy battle saved only as a child log
nothing of its state is saved at all: unit tables, the fog grid, victory and economy rules come
from the content the setup names; every index, cache and staging structure of the battle is
rebuilt by re-simulation. Restore and continue proves the rebuild changes nothing.

## Restore and continue

`run_restore_and_continue` saves at sampled ticks of a run, restores, continues, and compares
every later tick's state hash with the uninterrupted run. The tactical adapter
(`tactical_continue_case`) runs the reference on one executor and each restored battle on
another, optionally with scrambled storage. CTest `checkpoint_restore_continue_corpus` runs it at
three ticks of every tracked tactical replay of the replay corpus (no content tables, as the corpus
runs them), continued on 1, 2, 4 and 8 workers; `checkpoint_container_contracts` runs it over a
synthetic battle with sensors, motion, combat and durability, a staged battle with fog,
in-flight projectiles and an unfinished sliced path search. A refusing tick executor proves
that loading a full-state checkpoint performs no battle ticks.
The continuation adapter also requires zero re-simulated ticks for every new save.

## Older battle records

A history or admission record in the conflicts section embeds the battle setup as a tactical replay. When that setup's
campaign extension was written by an older build (versions 5 and 6; this build reads 7 and 8), the replay parser fails with
its own code (`EAWR-SIM-0314`, used by nothing else) and the load refuses the save with `EAWR-CKP-0112` and a message naming
the battle record. Every other unreadable setup stays an invalid tactical entry, with its reason. The format is not read (no
pre-1.0 save compatibility).

`recover_checkpoint_history` is the host-side way out for `EAWR-CKP-0112` only. It loads the save, replaces each unreadable
battle setup with an empty one and drops the latest battle summary when its record is unreadable. The galaxy state must equal
the saved one (state hash and both clock speeds), and every other byte must too: each section except the three it rewrites is
compared with the saved bytes, the conflicts section record by record with the setups of the replaced battles set aside (the
loaded game builds a new setup for each from the galaxy state, which must read as an ordinary one), the return section with the saved return state followed by "no summary", and the resume section outside its capture
commitment (bytes 32..64). The result is a new ordinary checkpoint written by the usual capture; the strict loader accepts it,
so every peer that receives it reads the same bytes. A save with a battle in progress is refused: its battle record cannot be
replaced.

## Diagnostics

| Code | Meaning |
|---|---|
| `EAWR-CKP-0101` | malformed: truncated, another magic, unknown flag, bad framing, trailing data |
| `EAWR-CKP-0102` | another format or section version |
| `EAWR-CKP-0103` | saved by another build: an identity differs |
| `EAWR-CKP-0104` | over a bound: size, section count, seats, conflict record |
| `EAWR-CKP-0105` | the payload digest differs: the checkpoint is damaged |
| `EAWR-CKP-0106` | sections out of ascending order |
| `EAWR-CKP-0107` | an unknown section marked required |
| `EAWR-CKP-0108` | a section's own content is invalid |
| `EAWR-CKP-0109` | sections or header disagree with each other |
| `EAWR-CKP-0110` | the restore failed: re-simulation failed or reached another state |
| `EAWR-CKP-0111` | a save request that cannot be saved |
| `EAWR-CKP-0112` | a finished-battle record in the conflicts section was written by another build (see Older battle records) |

Codes up to `EAWR-CKP-0115` are reserved for this container.

## Not yet covered

- Scenario-seam spawns and removals round trip through child-state; legacy child-log-only saves
  cannot reproduce them.
- External script engines with mutable state outside scheduler graphs need their own native
  save/restore participation. Tactical reinforcement
  search inputs and results are included in child-state.

Since payload version 7 the goal runtime component's build tasks retain staging and
associated producer separately, state-entry frame, salvage/allocation/joining and synchronized
staging flags. Task publications and task-generation revisions are derived and invalidated
on restore; they are never a fresh initialization substitute. BTP-U02 remains the qualified
retail task team-index save/load asymmetry.

Goal payload version 7 also retains the Potential target-contrast-disabled choice made by
unstaged GC Produce_Force (WGA-341); it is independent of the authored IgnoreTarget flag.

Campaign extension 10 adds 512 to the payload version for a new story battle or when
any starting relation differs from teams. Story scripts can change teams while unrelated
stances keep their starting values. The last part holds a uint32 roster count followed
in player ID order by three uint64 masks per player (defined, allied, enemy). Bits identify
target roster positions.
A defined pair with neither outcome is neutral. The masks exclude self and pairs of seats.
The reader rejects overlapping outcomes, outcomes outside the defined mask, unknown positions,
wrong counts and, outside story battles, redundant tables. Older child logs without this
part use team relations even in a story battle.

TL-24 adds 134217728 to the domain only when a story battle has directional script stances.
After any changed movement rules and before the state fields, a uint64 count precedes strictly
increasing (caller, other) uint32 player ID pairs, each followed by one boolean byte (ally if true,
enemy if false). Both players must exist and differ, and at least one must have no seat. An empty
flagged table is invalid. With the bit absent the override table starts empty.

The combined campaign and tactical field inventory uses raw child-state domain 38 plus the additions below (lower domains are refused as an unsupported child state domain),
including retained garrison tech, the manual hangar readiness flag (FL-17), and the
appended Lucky explicit-autofire-preference and spent-lock booleans in each ability
slot (WLK-03 to WLK-05). The existing target and optional hardpoint retain a live
Lucky lock; the spent flag distinguishes a consumed hit awaiting recharge service.
WJM-01 adds each nested handler's jammer initialization, active state, registration state and remaining service count.
WFR-01, the first of the additions, was made when the base domain was 29. It selects raw domain 30 when any live unit has a nonzero fire-range bonus:
each unit then archives seven combat bonus values rather than six. Zero fire-range
state uses domain 29 and six-slot bytes; domain 30 with all range
values zero is noncanonical and refused. Both domains preserve checkpoint continuation.
TL-03 adds 2 to the domain (31 without, 32 with a fire-range bonus) when any live unit has the Lua
`Make_Invulnerable` flag: each unit then archives one extra boolean after its position history.
A flagged domain with no flagged unit is noncanonical and refused.
MV-40 adds 4 to the domain (33 to 36) when any live unit's order or queued waypoint leg carries a final
facing: each order then archives its optional yaw after the hazard flag, and each queued leg after its append
flag. A facing domain with no facing is noncanonical and refused.
SSU-03 moved the base domain to 37 (the 29 to 36 range above is now 37 to 44 with the same optional adds). WDP-02 adds 8 to the domain (45 to 52) when any live unit holds a deploy clip (a type whose SPOILER_LOCK clips move a
weapon bone): each ability state then archives its optional deploy clip (running clip, switch frame, start frame) after
the optional Mc30 script. A deploy-clip domain with no such unit is noncanonical and refused. Lua `Prevent_All_Fire` adds 16
(domains 53 to 68 with the other adds) when any live unit holds the hold-fire flag: each unit then archives one more boolean
after the invulnerability flag, and a hold-fire domain with no held unit is noncanonical and refused. A last add of 64 (domains 101 to 164 with the other adds) marks any live unit carrying a Lua `Hide`, `Set_Selectable(false)` or `Prevent_AI_Usage(true)` flag: each unit then archives its optional view flags (hidden, unselectable, AI-excluded) after the hold-fire flag, and such a domain with no flagged unit is noncanonical and refused. Domains above 68 are
unsupported. These optional fields
select a domain within the current format family. Script creation of data-defined units (direct creation of units, squadrons and companies) moved the base domain from 37 to 38 (every domain above shifts by one: 38 to 293): each script-view unit archives its creation reference after its view flags, and a unit made by script creation is checkpointed and hashed with it. Earlier raw child-state domains, including every 37-based domain, are refused;
the committed small skirmish save is regenerated with the format change.
TL-20 adds 2048 to the domain (up to 4133 with the other adds) when a script reinforcement (a `Reinforce_Unit` creation, whether or not it obeys the reinforcement rules) has not arrived yet, so from its call to the poll that brings it in: after the state field list the checkpoint then carries the waiting creations in creation order, each the uint32 issuer, uint64 command sequence, uint64 type, uint32 owner, the requested point's three int64 raws, the uint64 creation reference, the uint32 creation flags (a `Reinforce_Unit`'s: not zero and without the facing flag 4), the uint32 next search attempt and an optional boolean AI exclusion. The addition is absent when no creation waits: such a battle saves the domain and bytes it did before, existing saves load unchanged, and a +2048 domain with no waiting creation is noncanonical and refused.
TL-22 adds 4096 (up to 8229 with the other adds) while a unit a script sent away is flying out: after the waiting creations, when any, the checkpoint then carries the departing units in ascending ID, each the uint64 unit, uint32 frames left (1 to 90) and the boolean keep-link flag. The addition is absent when no unit departs, and a +4096 domain with no departing unit, with a frame count outside 1 to 90, or with a unit that is also arriving is refused.
EX-63 adds 8192 (up to 16421 with the other adds) when a live unit carries an object it took in during the battle (a reinforcement's passengers or riders): every carried object then archives its optional held position (a presence byte and, when present, three int64 Q24 raws) after its combat-preserved flag and before its members. The addition is absent when no carried object has a held position, so checkpoints without one keep their bytes and hashes, and a +8192 domain with none is refused as noncanonical. Objects the setup places carry no held position: they are held at their carrier's setup position.
T-10 adds 16384 (up to 32805 with the other adds) when any live unit's combat state holds a weapon handoff or a missing formation: each combat state then archives, after its weapons, the uint64 handed target, the uint32 handed hardpoint and the boolean missing-formation flag of space-weapon-fire T-10. The addition is absent when no unit holds either, and a +16384 domain with none is noncanonical and refused. A combat state's canonical bytes carry the same three values after its muzzle pairs, behind a zero word, only when one of them is set.
WPJ-08 adds 32768 (up to 65573 with the other adds) when any live projectile has a nonzero acceleration per frame: each projectile then archives that int64 Q24 raw. The addition is absent when none has one, so other checkpoints keep their bytes, and a +32768 domain with none is noncanonical and refused.
TL-29 adds 65536 (up to 131109 with the other adds) when a script switched any live unit's reveal service: each unit's archived script flags then end with its int32 disable counter (-1 or more). The addition is absent when every counter is zero, and a +65536 domain with none is noncanonical and refused.
FC-78 adds 131072 (up to 262181 with the other adds) while a unit holds a jamming stamp a later frame can still read: after the departing units, when any, the checkpoint then carries the stamped units in ascending ID, each the uint64 unit and the uint64 tick of its last stamp. The addition is absent when no unit holds one, which is always so when the content's stamps last one frame, and a +131072 domain with no stamp, or with a stamp that is not before the saved tick or has aged out, is refused.
TL-16 adds 262144 (up to 524325 with the other adds) while a scripted arrival still holds at its start (a `Cinematic_Hyperspace_In` delay past 25 frames): each arrival then archives, after its scripted flag, its uint32 hold (the frames it still waits at frame 0). The addition is absent when no arrival holds, and a +262144 domain with none is noncanonical and refused, as is a hold on an arrival that is not scripted, is past frame 0, or is longer than 2^31 - 26. The arrival's canonical state bytes carry the hold in the word after its frame (zero without one).
Space-weapon-fire A-02 adds 524288 (up to 1048613 with the other adds) when any live unit's combat state holds an attack order's hardpoint handoff: each combat state then archives, after the T-10 values when present, the boolean split flag, the uint64 ordered target and the uint32 ordered hardpoint. The addition is absent when no unit holds one, a +524288 domain with none is noncanonical and refused, and so is a combat state that holds an ordered target or hardpoint without the split flag. A combat state's canonical bytes carry the same three values after the T-10 values, behind an all-ones word, only when one of them is set.
FC-61 adds 2097152 (up to 3145765 with the other adds) while an ordinary turret whose type has power clips stands without base power or still plays its power-up clip: every ordinary turret then ends with its uint32 count of turret turns left to wait. The addition is absent when every count is zero, and a +2097152 domain with none, or with a count above the length of the type's clip, is refused. The +1048576 bit is reserved and refused. The turret's canonical bytes carry the count after the return-to-rest byte, which then has bit 2 set, only when it is not zero.
PU-06 adds 67108864 while an account is beaten on land (its alliance lost its last ground structure): after the jamming stamps, when any, the checkpoint then carries the beaten accounts, a uint64 count and each uint32 player in ascending ID. The addition is absent when nobody is beaten, so other checkpoints keep their bytes, and a +67108864 domain with none, in space, without the losing-team bonus's structure types, or with a player that has no account is refused.
When the content has a reversed battlefield modifier, the state also carries the lasting player modifiers after the command
bonuses (WBR-04), sorted, each the source ID, the declared profile and the owner. Such content has its own identity, so no
other battle's bytes change.
It includes the retained hardpoint of each squadron's formation attack destination,
independent of its team's explicitly ordered hardpoint. It retains waypoint/retry state, ordinary turret
pointing, charged-shot and MC30 state, garrison birth marks, named ability locks,
radar publication, departure controllers, beacons, delayed blast amounts/mesh
contacts, the two preceding positions of a moving target (PHST), and each squadron's accepted
attack path with its route, member trackers and refresh state (SQAP), and each player's
collected tactical salvage tally. Transform caches
remain derived. The shared Lua scheduler uses tactical save-v5; its galactic clock profile uses `eawr-script-galactic-save-v5`.
The GC scheduler blob retains ascending retired-provider IDs after its clock fields;
its full and optimized hashes include those IDs. Older GC scheduler blobs are refused.
The outer scripts section framing is unchanged; see [Lua persistence](lua-persistence.md).
WSPL-08 appends eight fields to each special-ability slot after its tracked targets: four booleans (turn on, attack clip started, beam fired, continuing after the target left), the entity the unit faces (zero for none) and three u64 frames (fire start, clip start, continuation end). They are the SUPER_LASER use state; every other handler keeps them at their defaults. The canonical state hash appends them only for a slot whose state is not the default (bit 8 of the slot's flag word), so units without a super laser hash as before.

### Optional tactical controller continuation

A child whose sealed setup contains the ADR-020 cooperative controller policy appends
one required `CTRL` continuation block to its existing child-state payload. It contains
uint32 tag `0x4c525443`, uint32 version=4, checkpoint-encoded effective policy,
uint64 live unit count, then ascending rows
of uint64 entity, uint32 controller seat, uint32 control kind and uint32 pending
Buzz request seat (zero without a request). Version 4 replaces version 3 and retains
the effective roster through trusted departure boundaries. Current live
controllers survive restore without an initial split or reclaim history. Pending gifts
remain in the sealed command log, including the recipient and authenticated sender.
The block then retains these pending-output records, in existing container order:

- uint64 ledger count; each ledger has uint32 player, two queues (uint64 count,
  then uint64 entry ID and uint32 initiating seat per entry), and a sparse pool
  map (uint64 count, then ascending uint64 purchase token and uint32 seat).
- uint64 respawn batch count; each batch has uint64 due frame, uint64 object
  count, and uint32 last controller per object in the batch's existing order.
- uint64 spawner count; each ascending row has uint64 entity and uint64 shared
  output ordinal. Successful births advance the ordinal; failed placement does not.

The sealed child log
retains policy/roster and pending-command provenance through replay extension 18 and
command tails. Restore validates identity/count, faction membership, active seats and
root/member consistency before publication; it never re-splits units. Pending records
must match their prefix identities and counts, pool tokens must exist, and retained
seats must belong to the output owner. Retained inactive seats are resolved to an
eligible controller when output appears. Missing, malformed
or unsupported blocks fail. Without the setup policy this block must be absent, leaving
the container, section versions and every ordinary continuation byte unchanged.

Artificial barrage aim markers retain control kind `none` and seat zero. They
identify an earlier source entity, carry no purchase identity or passengers, and
cannot be squadron roots or members. When their source is live, its owner must
be on a different team from the marker's declared owner. These markers never
receive an enemy player's command seat during creation, conversion or restore.

The optional tactical `CTRL` continuation requires version 4. Immediately after
its tag/version, it stores the effective controller policy with the checkpoint
archive codec, then the existing live-unit count and continuation records. Restore
checks that policy against the executed departure prefix of the sealed child log,
validates live root/member ownership and resumes without splitting again.

An opt-in ChildOwner appends `CTRL`, uint32 version 4 and the ordered pending child
input vector after its pause-ownership flag. Each entry contains its outer command
key, checked command-body bytes and producer sequence. The ordinary child-host
section also carries this optional tail, after its death-attribution rows, with a
uint64 count and per entry tick:u64, seat:u32, sequence:u64, producer:u64 and a
length-framed command body. Direct-owner version 5 and policy-disabled bytes stay
unchanged. The queue, effective roster and sequence cursors are authoritative;
normal battle return discards all temporary control state.

A story battle's ChildOwner (one with a story setup) then appends `STRF`
(`0x46525453`), uint32 version 1 and the ordered rows of the galactic objects its
`Reinforce_Unit` creations made when they ran (TL-20): creation identity, object
identity (0 when the galaxy had none) and the kept flag. The child-host section
carries the same rows after the optional `CTRL` tail, only when there is at least
one: `STRF`, version 1, a uint64 count and per row identity:u64, object:u64 and
kept:u32 (0 or 1). Restore checks the rows against the first reinforcement
creations of the sealed child log; a child restored without its steps makes the
rows' objects again and checks their identities.

An unsupported takeover records passive mode without stopping the match. Live roots
and scheduled outputs may retain an inactive seat of their own faction in this
mode; restore validates membership, and the inactive seat grants no authority.

## Offer pool

Every planet carries an immutable, location-adjusted production offer table. A large layered campaign has about 1150
offers on each of about 145 planets, and the session recording, the production state and the owner barrier each used to
write every table: a Remake co-op save at tick 3000 stored about 72 MB of offers three times. Galaxy section version **56**
stores them once.

Required section 21 (`offer-pool`, galaxy version) is: u32 row count; that many offer rows in the replay's row layout
(the one `ProductionOffer` encoding, no second copy of the layout); u32 table count; then per table a u32 length and that
many u32 row indices. Rows and tables are deduplicated by exact value and numbered in first-seen order while the save is
written (session recording, then production state, then owner), so the bytes are the same on every host and worker count.

The three writers replace each planet's offer rows by one u32 table index:

- the session section's embedded recording is the replay in its pooled form: the production extension's marker is **9**
  where a standalone replay file has **7** (the replay file format itself is unchanged). Reading marker 9 needs the pool
  and reading marker 7 with one is refused;
- the production section (6) is the production state with marker 9;
- the owner barrier (17) writes the planet's offer table as the index.

Since galaxy section version **88** the pool also holds the income offer basis (one row of u64 planet, u64 type, i64 price
and i64 seconds per planet and offer), which the same three writers used to repeat: in a 117 MB heavy-battle save those
rows were 60 MB. After the production tables the pool section has a u32 income table count, then per table a u32 length and that many
32-byte rows; equal tables are stored once, numbered in first-seen order with indices of their own. The writers store one
u32 index: the recording's income extension and the income part of the production section then start with **0x83** where a standalone
replay has **3** (the high bit marks the pooled form of that income encoding version), and the owner barrier writes the
index in place of the rows. The state hash and the replay file keep the rows inline.

A table that differs from the others is simply another pool entry, so the writers never refuse over it. A restored game
must still match its setup: the restore validation refuses a live production table that differs from the setup's, as it
does for the inline form. Restore decodes the pool first (every index must lie in range, no trailing bytes) and
planets with equal tables share one row vector in memory. The state hash digests each table's rows, never the
checkpoint bytes, so it is unchanged. The frontier digest (the history chain) still covers the standalone replay
bytes with the tables inline, the same bytes `GameSession::history_frontier()` seals during play; a load re-derives them
from the pooled recording before it compares. Reloading the saved bytes must re-save to the same bytes, which also
refuses a pool that holds one table twice.

## Pending actor notifications

Galaxy section version **55** adds the optional `prevent_ai_usage` and `prefer_ground` fields to each pending actor change in the galactic owner, and retains the world actors' story AI-usage facts. Version 54 and earlier galaxy sections are refused.

## Agreed capture and resume metadata

Since galaxy section version 56, required section 19 (`multiplayer-resume`, version 1) retains the logical player and seat
identities, active and departed seat flags, team leads, faction control and AI configuration,
and producer sequence cursors, independently of ephemeral transport peer indices.
Its four u64 clocks are completed tick N, first send tick N, first seal tick N and initial
hash-record tick N. Four SHA-256 values follow: canonical capture commitment, whole-game state digest,
chained input frontier digest and initial network-monitor state digest. A u64-framed
network continuation blob follows (at most 64 KiB). A u32 interactive seat is always zero; local observers
remain outside canonical multiplayer bytes. A u32 player count and player/faction/flags u32
triples precede a u64-framed roster archive (seats, optional control state, ordered producer cursors).
The capture commitment hashes `eawr-gc-capture-v1`, the completed tick, galactic frame,
header frontier and each authoritative section's ID/version/framed bytes except sections 12 and 19.
Section 12 is descriptive and mounted descriptions can legitimately differ between peers, so it
is excluded from cross-peer commitment on both solo and multiplayer captures. The host inserts its
own immutable description into the published file; the container payload hash and strict codec
still validate it independently. This changes the commitment input, not the replay wire layout.
Optional presentation and private inbox sections never enter that commitment. Loading requires
this commitment and an exact recapture of roster, frontier and continuation against the restored owner.

The `GALACTIC_USABILITY` component requires version 4. Every policy, including policy 4,
retains its ordered site IDs as well as its frame, pending flags and publication revision.
The record-sync site digest uses `GALACTIC_USABILITY-v2` and includes the same ordered IDs.
Restore performs no producer refresh and preserves the next ordinary deadline exactly.

### Multiplayer player-save barrier

Any commandable human seat can admit the ordinary player-save request through sealed GC input
(a guest may save, and a survivor may save after the host departed). After it executes, every
peer stops new gameplay admission and reports the end of its already sealed or accepted
input. The barrier leader, the lowest-numbered peer that still votes when the barrier begins
(the host while it is present), chooses their maximum as completed barrier N. Only one barrier
runs at a time: a request that lands during another barrier is retried by its requester.
Peers keep servicing transport and drain all accepted commands below N; no private inbox
becomes authoritative save input. At N each peer captures and exchanges the canonical
capture, state and chained-frontier SHA-256 values. Only equal proofs from every peer
allow the host's release and each peer's scheduled history-base commit.

The requesting peer adds its local presentation/repository hints after agreement, then queues the bytes
to the existing atomic disk publisher. The prebattle autosave is the exception to "only the requester writes": every peer in
the barrier writes its own `Auto Save` of the same agreed state, so the campaign can be resumed when the requester's machine is
gone. Such a copy has no save outcome on that peer, is never retried and blocks no other save; a failed write is named in that
peer's save log line (`write_failed`) and changes nothing for the match. Admission resumes independently of disk success;
a failed write reports a failed save without undoing a peer's committed capture boundary.
A capture refusal, interrupted roster/timing transition or mismatched proof asks the
leader to release the save barrier with failure before history commit. Only the leader's
terminal release can resolve a barrier: a peer's release-0 is a refusal request sent to
the leader, not a local rollback. The leader may refuse on its agreement timeout before
commit. Once proofs match, peers retain the hold across ordinary completeness timeouts
until the leader's release arrives. A closed leader stream ends the peer's session through the normal connection-loss failure route.
A missing terminal decision is bounded to 120 seconds after matching proofs (or from
barrier start while still awaiting proofs/refusal). Expiry ends participation with
`save barrier unresolved: host connection lost`; it never commits or rolls back history.
Wall-clock affects session termination only. A received terminal decision is serviced
before expiry, and remaining participants use the existing departure handling.
Multiplayer tactical player saves retain the existing WGS-152 refusal.

The campaign owner requires version 9. Since version 6 it appends ordered network producer maxima and
a byte-counted network continuation blob after the story callback sequence. These include refused wire attempts, which consume transport
sequences even when simulation submission refuses them. Resume retains these maxima along
with owner cursors across repeated saves, merging each seat by maximum even when absent
from the fresh transport epoch; a fresh transport epoch starts send/seal/hash clocks at N.
Save control kinds 86..89 carry drain frontier, host cutoff, three-digest proof and release.
Each begins with its u8 kind and u64 triggering completed tick. Drain/cutoff append u64,
proof appends 96 bytes, release appends u8 success. Streams authenticate all voters; only
the host can choose a cutoff or issue a terminal release. Duplicate contradictory controls refuse.

The network continuation blob is the adapter's canonical shared-clock state: u8 policy,
u64 speed-window length, u32 maximum changes, u8 pause-actor presence and u32 seat,
u32 history count with ascending u32 seat/u32 length/u64 tick rows, then u32 debounce
count with ascending u32 seat/u64 tick rows. Restore checks policy, agreed limits,
roster, ordering, bounded counts and past ticks before activation. The initial monitor
digest uses the saved whole-game digest plus these bytes under the existing
`eawr-galactic-lan-clock-v2` domain for limited policy; unrestricted policy uses the
whole-game digest directly. This retains shared speed budgets and pause debounce without
resetting admission on resume. The network continuation is covered by the capture commitment.


### Staging distribution and restored launch

GC checkpoint starts retain the format above and GCSU v6. Pre-setup message kinds
90 through 94 carry manifest, chunk, progress, restore proof and cancellation.
Every frame begins with u8 kind and u64 selection epoch. The manifest adds u64 file
length, u32 peer count, u32 staging peer indices in dense setup order, then u32
encoded-offer length and the ordinary canonical setup offer. Its GCSU payload
carries the original saved roster, N and file/state/frontier/mapping digests.
Installed campaign metadata and the original recording setup supply the roster;
current active/departed seats are validated from required resume section 19.

The manifest may end with one optional extension: a u8 marker, then its payload. Marker 1
is the recovery identity of a recovery-only room. Marker 2 carries display-only metadata,
two length-prefixed plain-text blobs: the saved-game description (at most 160 bytes) and
the save date (at most 80 bytes), both sanitized for menu display. The metadata is
untrusted text, excluded from the setup offer and from the restore proof. An absent
extension is the legacy lobby form, and an unknown marker is refused. This is not a
format bump: these are pre-setup lobby frames that never enter a save or replay, and the
connect hello already rejects peers with a different build identity, so builds that differ
here do not exchange manifests.

A chunk adds u32 zero-based index, u8 final flag, at most 65536 file bytes, and,
only on the final chunk, the file SHA-256 again. Progress adds u64 cumulative
received bytes. The host permits four outstanding chunks per receiver. Proof
adds the four 32-byte GCSU digests in file/state/frontier/terms order, after the
receiver has privately validated its checkpoint and exact restored state.
Cancellation adds u32 text length and bounded plain-text refusal reason. The
whole file remains capped at 1 GiB; a silent transfer expires after 30 seconds
without progress. The whole transfer deadline is at least 600 seconds and scales with aggregate
file size and receiver count at 20 Mbit/s plus two minutes for setup and restore. Cancellation
retains the room and requires a fresh selection epoch for retry.

Selection epochs belong to one room (legacy EAWR-9795). A host counts them again from the start in
every room it opens, so a peer that stays in the game from an earlier room forgets its epoch
high-water mark, and any transfer, selection or clear notice of that room, when the room
identifier changes; within one room an older epoch is still refused as stale, and the peer
logs the dropped manifest with its epoch, its high-water mark and the reason. The cancellation
text of a silent receiver names the receivers: `idle_progress_deadline: peer 1 sent no progress
for 30 s`. Nothing here changes a saved file or a frame's layout.

The mapping commitment binds the epoch, file length, room/options, seed, delay,
absolute final horizon and each authenticated staging peer/admitted identity to
its assigned saved logical seat and faction. Membership or consequential choices
invalidate selection; choosing a new campaign explicitly clears it. Every saved
active human needs exactly one connected peer, and an inactive seat cannot be
reactivated by assignment. A new selection clears all ready votes, and the
ordinary setup acceptance still requires every peer after restore proofs agree.
The frozen lobby revision supplies a fresh transport epoch. Lockstep records its
first hash at completed N, seals from N and executes N to N+1, with producer
sequences continued by saved logical seat. Checkpoint-based in-match recovery
remains a separately provisioned service; this start does not enable rejoin.

### History boundary and capture failure

A solo SaveRequest schedules the history base at its completed command boundary.
It does so before the local capture and disk write, so a failed capture or write
can leave the next save referring to a history base for which no file exists;
the replay oracle then requires that unavailable base. Multiplayer schedules its
base only after the peers agree on the canonical capture, independently of disk
success. Calling `save_game_checkpoint` directly does not move the history base;
loading a checkpoint schedules the loaded boundary for the next step.

## Campaign transport and rules split

Since galaxy section version 56, the recorded replay keeps
an explicit local/networked transport override independently of campaign balance.
The setup v2 identity seals the rules flavour as well as transport. Both are
reconstructed from the saved setup and identities; loading with a different
flavour or an earlier format is refused. The C++ generators upgrade the checked-in
replay corpus when its serialized data changes; checkpoint fixtures are produced
at test runtime. The ground-removal format change leaves the existing replay
corpus unchanged, as described below.


## Ground corruption removal ability state

Galaxy section version **53** uses galactic constructor codec **11**, ability
service state codec **10**, and galactic state encoding **19**. Constructor data
retain the named removal profile, activation cue, text identity, cost multiplier,
duration, initial enablement, despawn and hero flags, activated preview names,
and each planet's removal base cost. Per-actor ability state retains removal
enabled/cancelled flags. Existing saved transition fields retain the running
removal deadline and completion state. Earlier constructor/service versions are
refused rather than filled with guessed removal inputs. The existing synthetic
GC replay corpus remains unchanged: none of its twelve replays contains the
ability-host extension or embeds the full game checkpoint. Two generator runs
produce identical existing files and pins. The stored tactical checkpoint has no
galaxy section; its fixture and installed-game replay pins are independent.

## Galactic object script host

Galaxy section version **57** extends the scripts section with an optional
GameObject scheduler graph. Its saved attachment registry, Lua threads and
pending scheduler events are restored with the owning galactic world before
object service resumes. The scheduler graph participates in the script barrier
digest; an object-host presence mismatch rejects restoration. The module bytes
and bindings are reconstructed from the mounted content identity, not from
checkpoint data. This change does not modify the galactic replay corpus.

## Raid movement and starbase waits

Goal payload version 18 added this block kind. The block kind inventory
includes the global starbase wait (GAR-03): `destination_object` retains the
planet, `side` retains the validated integer level 0..5, and `instance` owns the
wait independently of a TaskForce (`taskforce` is zero). Completion reads the
current qualified base level after restore; no timer or cached success is saved.

The separate `galactic-production` payload requires version **11**. Each
movement row appends one canonical boolean word, `raid`, after `freestore_actor`.
The ordinary destination and goal/TaskForce/block identities still own its
multi-hop continuation. Freestore movement cannot carry a raid choice. Earlier
goal and production payloads are rejected; no compatibility decoder is retained.
Both changes form one raid/starbase format update. These AI-only records do not
alter the existing synthetic galactic replay corpus; its upgrade dry run remains
the verification of that boundary.


## Proposal desire request blocks

The galactic goal payload requires version **23**; version 19 added this block (WGA-497..502), and version 23
adds the purchases that wait for a planet (WGA-521..523) and each goal's proposal frame and production estimate (WGA-524). The
TaskForce-free proposal-search block saves its calling plan instance plus a typed
request: selected player, canonical goal-type name, AI target, single-precision
amount and absolute synchronization-frame deadline. The selected player can
differ from the block's semantic plan owner. Full archives, incremental records
and rollback use the same field inventory; restoring resolves the retained
references and never restarts the timeout. Unknown goal types or missing owners
are refused. Older versions are refused, with no compatibility reader before 1.0.

A poll writes the matching selected player's proposed-goal record; the resulting
raw desire already belongs to ordinary goal state. There is no success latch,
background retry, periodic modifier or reversal record. An unsuccessful poll
changes no proposal. Tactical block archives retain their existing field inventory.

## Save log

Every peer prints one line per save barrier. It is an observer: its numbers come from clocks read once per phase of a barrier (never
per tick) and never enter state, a hash, a save byte or a network frame. An agreed save prints at the commit; the line of a peer
that writes a file (the requester, and every peer for a prebattle autosave) waits for its disk write (or, if the session ends first, prints with the publish and disk fields `none`).

| Code | Meaning |
|---|---|
| `EAWR-SAVE-0201` | an agreed save. Every voter proved the same capture and the leader released it. The line names the requesting seat and local file. |
| `EAWR-SAVE-0202` | a refused save. The line names the requesting seat and intended local file. `refusal="..."` gives the reason and `attempt` counts refused barriers through this one. |
| `EAWR-SAVE-0203` | a battle prompt that opened inside the autosave window: no pre-battle autosave was requested (`tick`, `last_save_tick`, `since_ticks`, `window_ticks`, all agreed ticks) |

Fields, in order: `seat`, `tick`, `epoch` (the trigger tick), `cutoff_tick`, `attempt`, `leader`, `voters`, `role` (`writer` or
`peer`), `bytes`, `requester` (the producing game seat, while `seat` identifies the logging peer), and `file` (the quoted
filename including the extension, without a directory). Every prebattle copy logs `file="Auto Save.eawrsave"`. A manual
save name stays on the requesting peer, so other peers log `file=none`. A refusal adds `refusal` after `file`.

The timing fields follow in milliseconds for `begin_to_cutoff` (drain frames until the leader's cutoff is known), `cutoff_to_limit`
(this peer's own ticks to the cutoff), `capture` (the whole own capture) split into `recording`, `replay`, `sections`, `frontier`
(the sealed history boundary), `hash` (the full state hash including script and AI state), `scripts`, `ai`, `owner`, `resume`,
`other` and `serialise` (the container write); `proof_wait` (own capture end until the last proof arrived: the wait for the slowest
peer), `release_wait`, `commit` and `total`; then `slowest_peer` with `slowest_proof_ms` (arrival of its proof, from this peer's
begin), `frames_out_per_peer`, `frames_in`, the `publish_ms` (sim thread) and `disk_ms` (disk thread) of the file this peer writes, `none` without one,
`write_failed="<code>: <reason>"` only when that file could not be written (its times then read `none`), and `peers=` with
one `<peer>:drain_ms=..:proof_ms=..:frames=..` row per voter.

One agreed save does its capture, history boundary, state hash, capture commitment and container write once per peer. The peer
keeps the container it wrote and the boundary it sealed, so the commit does not rebuild the boundary and a peer that writes edits the
container for the file instead of parsing its own bytes; the saved bytes, the proof digests and the boundary are those of the plain
save (tests count the calls, and compare the bytes with `save_game_checkpoint`).

### How long an agreed save may take

A capture takes as long as the save is big, so no limit counts from the click (legacy EAWR-8954).

- The leader sends the cutoff one pump before it captures. A send only queues, so capturing in the same pump would hold the cutoff
  back and the players would capture one after the other instead of at the same time.
- A peer inside its capture sends the session's busy notices. The leader gives a silent voter the completeness timeout (30 s) and
  the other players give a silent leader 120 s; both waits start again when the cutoff is known and when the peer's own capture
  ends, and notices extend them up to the busy wait cap (300 s). The 120 s also start again with every tick the player still has to
  run up to the cutoff.
- The leader always decides before the others give up on it. A player who is done therefore also counts the notices of every voter
  whose drain or proof is still missing, and the arrival of the last one, because those are what the leader waits for. Its cap for
  them starts at the leader's last notice, the moment the leader's own wait starts, and its 120 s come on top.
- A capture ends its pump; the decision and the next tick come in the pump after it. The pump's clock is from before the capture, so
  going on would count the capture in the wait for the next input and end the match of a leader that captures last.
- The save dialog gives up after 60 s without progress. Progress is a completed tick or an open barrier. A save request that waits
  out a stall of the match is therefore kept, and a wait that progresses for ever ends after 10 minutes.
- When a player is known to be missing (no link to them, or silent for 30 s) and no barrier is open, the dialog gives up after one
  second without progress, so that it does not cover the disconnect dialog and its choice.

## Galaxy section 63 (legacy EAWR-8449)

The seat-control record of an active child battle gains the multiplayer readiness gate: `ready_deadline_tick` (u64), the resolved
flag (u8) and one `{seat, ready}` row per active human seat at the start of the conflict, after the join rows. Galaxy sections
require version 63 and GC state encoding 26. Older project checkpoints are refused (no back-compat before 1.0). See
docs/multiplayer-readiness.md for the gate.

## Galaxy section 66 (WST-42)

Each planet access row (state section 19) ends with one more byte: whether the story disabled invasion of the planet (`ENABLE_INVASION`;
0 enabled, 1 disabled, anything else refused). A row is planet `u64`, restricted `u8`, local reveal `u8` (0 none, 1 hidden, 2 revealed),
invasion disabled `u8`: 11 bytes instead of 10. The access generation does not change with this flag, because the AI does not read it.
This flag came with section version 66. Galaxy sections require version 92 and GC state encoding 27. Older project checkpoints
are refused by their section version (no back-compat before 1.0).

## Galaxy section 73 (WGA-517/518)

The AI perception component moves to version 6: it adds the ground-conflict stamps and the conflict-role stamps described under
`GALACTIC_PERCEPTION` above. A queued battle notice in the AI lane inbox also carries the invading and the defending player id
after the conflict planet. Older project checkpoints are refused by their section version (no back-compat before 1.0).

### Pre-battle autosave window (legacy EAWR-8828)

A multiplayer battle prompt requests the reserved pre-battle autosave only when no agreed save of any kind (pre-battle autosave,
manual save, quick save) COMMITTED in the last 20 minutes of play, counted in agreed session ticks (36000 at the galactic tick
rate), never by a clock. A save commits when every voter proved the same capture and the leader released it (the barrier's commit,
the same tick on every peer). A refused or failed barrier commits nothing and restarts nothing, so the next prompt inside the window
saves; a disk-write result on one machine is never read. The first prompt of a session, or after a load, always saves (the last
commit tick is not in the checkpoint); manual saves and the save on exit stay unconditional. Every peer takes the decision when the
prompt first shows, from the agreed completed tick and the tick of the last commit, so a writer that takes over after a host drop
holds the same answer and the prompt stays unsaved. A player who returned to a running match holds no commit tick until the next
save commits: if that player is the writer, the next prompt saves once although the window is open. That save is an ordinary agreed
save on every peer, so nothing diverges. A return does not depend on these saves: it takes a fresh base of its own
(galactic-mp-recovery.md). A skipped prompt prints `EAWR-SAVE-0203` on every peer. The window is
`LiveSaveOptions::prebattle_autosave_gap_ticks` (0 saves before every prompt).

Limit: only the pre-battle autosave leaves a copy on every peer (see "Multiplayer player-save barrier"). A manual save restarts the
window too, but only the player who asked keeps its file. While players save by hand at least every 20 minutes, the `Auto Save` of
the other players is not renewed and can be older than the window.

### Fleet grouping

Tactical domain increment 4194304 matches replay tag 27. Increment 33554432 accompanies any grouping, changed or retained movement domain. Without 33554432 an older active save reads the original fields and retains its exact hash through restore. The next battle tick adopts the default side share and records the transition in replay tag 27. Frozen searches with no side fields finish using circles. A sliced search footprint includes sweep, room, hull half width, side room and optional ordered yaw. A leaf includes its resting room, side room and optional facing override (zero vector when absent). Changed rules append the Q24 side share.

The live space movement overrides use child domain increment 8388608 and the ordered SpaceMovementRules fields only when changed. A reset with retained formation data uses 16777216 when the start rule was off. The grouping layout adds a fleet key, local XY offset, heading and pacing byte (0 idle, 1 ordinary shared landing, 2 fleet turn with a passing check, 3 such a turn after its landing) to a participating waypoint route and the bounded list of ignored members and transit flag to sliced searches. In that layout each saved motion profile includes the Q24 minimum turning speed share after the bank angle. Zero selects AV-17. Restoring a sliced search repeats its speed choice from those frozen limits before replaying the recorded expansions. Canonical waypoint version 3 records participating routes. MRUL records changed movement rules. Without changes or fleet state an off battle retains its previous bytes.
