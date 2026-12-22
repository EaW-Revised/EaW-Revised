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
| 11 | child-state | a battle's full state | v12, below |
| 12 | mod-list | ordered mounted mod descriptions | v1 |
| 13 | tactical-return | persistent hero returns, upgrades and structure markers; latest tactical result and its conflict context | v1 |
| 14 | galactic-ai | completed boundary and versioned native AI components, including retained funding and the async lane's pending slices plus, when it is not empty, the queue of world events the AI has not received yet (`galactic-async`; optional trailing block tagged `eawr-gcai-lane-inbox` v4: v2 (legacy EAWR-6378) actor notifications carry the world scripts' AI-usage writes; v3 (legacy EAWR-6917) the story's AI control switches are queued until the next window start; v4 (async step 2b) refusal entries carry the consequence of a hop or purchase the world refused while a slice applied (kind 8: consequence kind, player, fleet or purchase identity, the movement requests the hop leaves open). The block is absent only when the queue is empty and no applied control switch is recorded), followed on the async schedule by the billing view (`eawr-gcai-billing-view` v4: the visible and pending window publications, each with the AI funding ledgers, the purchase billing rows, the AI-owned native sync digests, the AI scheduler sync hash, the plan scripts' story-plot edits, the window's load diagnostics, its runtime load notes and the AI's GlobalValue writes, plus the credit and bill log since the visible one; absent while no publication exists) and the story-owned GlobalValue store (`eawr-gcai-story-globals` v1; async schedule only), followed by the actors the async stage lost that the world has not yet applied or has refused (`eawr-gcai-stage-losses` v1: per actor the window's snapshot tick and the virtual tick of the slice that holds the loss; optional trailing block, zero bytes when the set is empty, so a save without a pending stage loss is unchanged) (legacy EAWR-6337), followed by a window the AI finished that the world has not adopted yet (`eawr-gcai-finished-window` v1, async step 3b: the AI tick that adopts it, the window's batch (snapshot tick, identity frontier, lane floor, slices) and its billing publication; optional trailing block, written only while such a window waits, which happens only on a test schedule that adopts a window's output after the window, so production saves are unchanged) | v2 (native state v2, lifecycle v3, outbox v2, lane inbox v4, billing view v4, story globals v1, stage losses v1, finished window v1; an older lane inbox or billing view block no longer loads, no back-compat before 1.0) |
| 15 | galactic-abilities | live ability preparations and lifecycle | galaxy sections |
| 16 | campaign-scoring | ordered build, death and ownership counters | galaxy sections |
| 17 | galactic-owner | full world/session barrier, consumed and future command/native cursors, admission queues, child owners and the story plot state, including pending actor changes and their AI-usage writes; each planet's production offer table is a pool index | galaxy v56 |
| 18 | land-state | terrain identity, Domination hold, occupancy, squad paths, movement and retained contacts | optional v25, absent for space |
| 20 | tactical-host | a standalone battle's script host: Lua scheduler, routed script commands, routing cursors, native AI | skirmish saves, v1, below |
| 21 | offer-pool | the one copy of every planet's production offer table | required, galaxy v56, [Offer pool](#offer-pool) |
| 22 | battle-debug | a battle used debug commands: first tick, count, last inner opcode (marker for the Load list); written only when used | optional, standalone battle saves, v1 |
| 23 | debug-console | the GC debug-used latch: first tick u64, count u32, last verb u16 (version 1) | optional, galaxy saves; ABSENT unless a debug command was applied, so a clean save's bytes are unchanged; inside the multiplayer-resume capture commitment when present (legacy EAWR-8377) |
| 0x8000 | presentation-hints | camera and selection per seat; never hashed | player saves |
| 0x8001 | live-input | deferred local orders and future command envelopes outside the completed simulation frontier | live player saves, v3; v4 when its two recordings reference the offer pool (every live save of a galaxy checkpoint) |
| 0x8002 | campaign-identity | authored campaign/set/difficulty, saving seat/faction and optional custom startup economy/hero values (WGP-190) | player saves of authored campaigns, v2 |
| 0x8003 | build-identity | UTF-8 `core::build_identity()` of the build that wrote the save (legacy EAWR-8648); a restore refusal reads it to say older, newer or different version; absent = made before the section | player saves from the live session, v1 |
| 0x8004 | seating-record | who held each logical seat when a multiplayer galaxy save was written: u32 count, then per seat u32 seat ID, u32 name length (at most 64 bytes, UTF-8) and the lobby display name (legacy EAWR-9796); never hashed, outside the multiplayer-resume capture commitment | multiplayer saves from the live session, v1; absent = made before the section |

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

### Land state (ID 18, version 25)

Version 25 adds the LC-71 Domination hold immediately after the Clear bit. A presence
byte of 1 precedes the recipient (u32) and remaining service count (i64). A zero
byte means no hold. These fields and the version enter the canonical land hash.
Restore checks the objective roster against live owners and resumes the saved count.
It never starts a hold from the roster. Both land version words must match version 25.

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

### Child state (ID 11, version 12)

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
hardpoint ([fighters](behaviour/space-fighters.md) FT-08, FT-09). Versions 1 to 11 are refused.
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

### Skirmish battle saves: tactical host (ID 20, version 1)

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
bytes left; the decoder refuses trailing bytes and any noncanonical encoding.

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
that only the viewer reads: `apps/viewer/src/skirmish_save_hints.hpp` ("EAWRSKH" v2: the camera's
render target, zoom and yaw, the map's name for the list, and results scoring; v1 omits scoring). The save list shows such a file as a
skirmish save; the Load list starts it from the front end or replaces the current solo battle.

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
scripts, mod-list, tactical-return and galactic-ai are required. Tactical-return and galactic-ai
have their independent version 1. Earlier project section versions are refused.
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
The current galaxy section version is **81** (`galaxy_section_version` in `include/eawr/checkpoint/game.hpp`),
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
Mod-list version 1 contains the bounded `eawr::mods` description encoding: u8 codec version 1,
u8 completeness, u32 count, then ordered entries with key kind, u32-length UTF-8 key and name,
optional authored version, and optional 32-byte content checksum. Unknown or manual identities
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

The campaign owner blob requires format 9; older owner blobs are refused. Format 9 (WST-45) adds no field: a galactic plot's `VICTORY` and `ENABLE_VICTORY` now act on the saved victory monitor, and a save from before that lost them when they fired, so its campaign could not end. Format 7 (legacy EAWR-236): each objective stores its suggestion as a Boolean and the owner's objective list is followed by the objective numbering counter, i64. Format 8 (story intake, 2026-12-01): the story state below always carries, after the flag table, the Lua event edits (WST-56), the TRIGGER_AI flags, the event counters (WST-32/34/35) and the speech queue (the last issued line id u64, kill count u64, then each line's id u64, owning player and name; WST-110), with no optional tails after the goals; and the owner scalar fields end with the pending story battle (optional: planet, invader, defender, map, plot, option bytes; WST-50), the skipped battle-end flag (WST-114) and the pending land mission (optional: request u64, planet, invader, defender, attacker faction, plot; WST-123). A save without story plots must have those three empty. After the auto-resolve resolver bytes it ends with an optional story state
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
When a goals owner is present, its eawr-tactical-ai-v11 inventory additionally retains the goal engine's enabled service clock
and whether its first staggered deadlines have been seeded, plus the proposal-block holders
owned by each goal. It also retains each AI player's synchronized stream (GFS-A24). The threat grid also retains each session player's per-cell last fully-fogged frames and the setup station limit (PE-25, PG-03); its previous fog rows are derived and are re-recorded from the restored tick. The immutable
controller configuration includes its authored goal-set extension. Pending holds survive restore.
Older native envelopes are rejected; pre-release saves have no compatibility guarantee.
The child's script digest composes the Lua digest and SHA-256 of these native bytes with
`eawr-tactical-host-v2`. The native closure configuration digest is cached once; runtime
serialization remains a full prepared-barrier inventory, with no incremental performance
claim. Parent galactic goal components use `eawr-galactic-goals-v4` to include explicit selected
template identity, complete immutable template/constants configuration and all eight learning
tables. The shared tactical engine inventory uses `eawr-tactical-ai-v11` (v11 adds each player's locked units, WTA-24: unit, commit frame, whether the locked order is bound and its issue tick); restore retains
outcomes, expiries, cumulative counters and synchronized RNG without reevaluating them.

Exact runtime/resync restoration preserves nested pause counts and emits no load prologue.
Player loads explicitly normalize pause to zero in idle galaxy mode, or one for a paused child or pending battle dialog
(WGS-43). A single-player zero-depth load takes the normal resume route (WGS-61). The first
typed prologue records pending child/queued-conflict context and reserved-autosave presentation
recovery (WGS-63/64); the existing conflict-entry route activates saved context, without
replaying wall-clock elapsed time. Presentation consumes those flags and the unhashed hints;
land-invasion/cinematic services are not implemented by this composition.

Tactical-return section 13 begins with the return owner's u64-length-framed canonical state,
then a u8 presence flag for the latest result. A present result has two u64-length-framed blobs:
the complete conflict context and complete battle result. The latter retains force dispositions,
final-blow and hero attribution, credits, upgrades, casualties, invasion offers, optional bounty,
tactical frames and reserved health data. Its conflict ID must equal the context ID. Counts,
flags, trailing bytes and canonical re-encoding are checked before installation.

Galactic-ai section 14 begins with u64 completed synchronization tick, u64 parent mode frame
and a u8 native-state presence flag. The clocks must equal the whole-game header. An absent
contributor has no trailing bytes; a present contributor has the canonical native envelope:
u32-length-framed ASCII domain `eawr-galactic-ai-native`, u32 version 1, u64 component count,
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

The `galactic-production` component uses payload version **9**. Purchase rows additionally
retain producing planet, requested type, channel, task-finished and salvage flags independently
of produced outer result. Each retained movement row ends with a u64 freestore selected-actor
identity (zero for ordinary plan/TaskForce requests). Registered freestore rows require a unique
saved actor with its tracked-block fact; completed rows retain that association until native
unit service retires them. After purchases and retained movement rows it carries a u64 silent
unbound-movement-refusal counter, a u64 byte length and the qualified freestore payload. That payload
starts with u64 version 1, then the actor count and ascending identity rows. Each row contains
21 u64 words: identity, original type, current owner, containing planet, semantic kind,
transport, transit, direct planet parent, optional safety (0 unknown, 1 false, 2 true), current
type, immediate parent, parent-is-planet, current-type member, hero, AI-usability, dead,
deleting, death clone, qualified, enroute and tracked movement. Boolean words are exactly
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

Optional section 0x8002 (legacy EAWR-3035) uses version 1: four u32-length-framed byte strings (authored
campaign entry name, its `Campaign_Set`, the setup difficulty name, the saving seat's faction name),
then the u32 saving seat and a u8 multiplayer flag (0 or 1). Names are copied from the loaded data
as authored, so mod campaigns and factions round-trip unchanged. A session prepared from an authored
campaign writes it with every save, and a restored session keeps writing it; synthetic galaxies omit
it. Listing decodes it without a restore and publishes it as `LiveSaveSlot::campaign`; a malformed
section lists as the slot's diagnostic. It is a preparation input only: `prepare_load` still checks
every header identity, so a renamed campaign or faction fails there, not silently.

Optional section 0x8004 (legacy EAWR-9796) is the seating record. The seat table (sections 2 and 19) already says which logical seat belongs to
which faction and whether it is active; the record adds who sat there, by the lobby display name, so loading the save in a room
seats each returning player on their own saved seat whatever the order they join in. It is written with every save of a multiplayer
game; a seat nobody in the room holds keeps the name an earlier save recorded for it. It is a hint for the lobby's first seat
assignment only: a missing, unreadable, truncated or newer-version record reads as no names and never refuses a load, and a save
made before the section existed loads unchanged. The host can still pick any seat in the room, and an assignment that does not fit the
save (another player count, a seat two players hold, a faction the save cannot take) is fitted again by the lobby, never refused.

Slots use bounded ASCII names without paths or leading/trailing spaces. Symlink slots are refused.
Listing is bounded to 1024 files; reads and captures retain the 1 GiB container limit. Listing and
load preparation run away from the presentation frame, and load validates a fresh owner before
replacing the old one. Its first publication is the saved galaxy or child frontier. A retained
child exposes its snapshot, fog and feed immediately, then waits for its prepared scene's readiness
handshake before resuming or reporting load success. Presentation hints retain selection,
summary acknowledgement and once-only briefing completion independently of simulation state.
The viewer's hint payload is 33 bytes: `EAWRUIS` and version byte 2, three u64 values
(summary conflict, selected planet, briefing conflict), then a u8 briefing-done flag.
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

The goal runtime component uses payload version **7**. Build tasks retain staging and
associated producer separately, state-entry frame, salvage/allocation/joining and synchronized
staging flags. Task publications and task-generation revisions are derived and invalidated
on restore; they are never a fresh initialization substitute. BTP-U02 remains the qualified
retail task team-index save/load asymmetry.

Goal payload version 7 also retains the Potential target-contrast-disabled choice made by
unstaged GC Produce_Force (WGA-341); it is independent of the authored IgnoreTarget flag.

The combined campaign and tactical field inventory uses raw child-state domain 29 (21 to 28 were the layout before the super laser use state and are refused as an unsupported child state domain),
including retained garrison tech, the manual hangar readiness flag (FL-17), and the
appended Lucky explicit-autofire-preference and spent-lock booleans in each ability
slot (WLK-03 to WLK-05). The existing target and optional hardpoint retain a live
Lucky lock; the spent flag distinguishes a consumed hit awaiting recharge service.
WJM-01 adds each nested handler's jammer initialization, active state, registration state and remaining service count.
WFR-01 selects raw domain 30 when any live unit has a nonzero fire-range bonus:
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
to the existing atomic disk publisher. Admission resumes independently of disk success;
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

The campaign owner requires version 6 and appends ordered network producer maxima and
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

The galactic goal payload requires version **18**. Its block kind inventory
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

The galactic goal payload requires version **19** (WGA-497..502). The new
TaskForce-free proposal-search block saves its calling plan instance plus a typed
request: selected player, canonical goal-type name, AI target, single-precision
amount and absolute synchronization-frame deadline. The selected player can
differ from the block's semantic plan owner. Full archives, incremental records
and rollback use the same field inventory; restoring resolves the retained
references and never restarts the timeout. Unknown goal types or missing owners
are refused. Version 18 is refused, with no compatibility reader before 1.0.

A poll writes the matching selected player's proposed-goal record; the resulting
raw desire already belongs to ordinary goal state. There is no success latch,
background retry, periodic modifier or reversal record. An unsuccessful poll
changes no proposal. Tactical block archives retain their existing field inventory.

## Save log

Every peer prints one line per save barrier. It is an observer: its numbers come from clocks read once per phase of a barrier (never
per tick) and never enter state, a hash, a save byte or a network frame. An agreed save prints at the commit; the writer's line
waits for its disk write (or, if the session ends first, prints with the publish and disk fields `none`).

| Code | Meaning |
|---|---|
| `EAWR-SAVE-0201` | an agreed save: every voter proved the same capture and the leader released it |
| `EAWR-SAVE-0202` | a barrier that ended without a save; `refusal="..."` names why, and `attempt` counts the refused barriers up to it |

Fields, in order: `seat`, `tick`, `epoch` (the trigger tick), `cutoff_tick`, `attempt`, `leader`, `voters`, `role` (`writer` or
`peer`), `bytes`; then milliseconds for `begin_to_cutoff` (drain frames until the leader's cutoff is known), `cutoff_to_limit`
(this peer's own ticks to the cutoff), `capture` (the whole own capture) split into `recording`, `replay`, `sections`, `frontier`
(the sealed history boundary), `hash` (the full state hash including script and AI state), `scripts`, `ai`, `owner`, `resume`,
`other` and `serialise` (the container write); `proof_wait` (own capture end until the last proof arrived: the wait for the slowest
peer), `release_wait`, `commit` and `total`; then `slowest_peer` with `slowest_proof_ms` (arrival of its proof, from this peer's
begin), `frames_out_per_peer`, `frames_in`, the writer's `publish_ms` (sim thread) and `disk_ms` (disk thread), and `peers=` with
one `<peer>:drain_ms=..:proof_ms=..:frames=..` row per voter.

One agreed save does its capture, history boundary, state hash, capture commitment and container write once per peer. The peer
keeps the container it wrote and the boundary it sealed, so the commit does not rebuild the boundary and the writer edits the
container for the file instead of parsing its own bytes; the saved bytes, the proof digests and the boundary are those of the plain
save (tests count the calls, and compare the bytes with `save_game_checkpoint`).

## Galaxy section 63 (legacy EAWR-8449)

The seat-control record of an active child battle gains the multiplayer readiness gate: `ready_deadline_tick` (u64), the resolved
flag (u8) and one `{seat, ready}` row per active human seat at the start of the conflict, after the join rows. Galaxy sections
require version 63 and GC state encoding 26. Older project checkpoints are refused (no back-compat before 1.0). See
docs/multiplayer-readiness.md for the gate.

## Galaxy section 66 (WST-42)

Each planet access row (state section 19) ends with one more byte: whether the story disabled invasion of the planet (`ENABLE_INVASION`;
0 enabled, 1 disabled, anything else refused). A row is planet `u64`, restricted `u8`, local reveal `u8` (0 none, 1 hidden, 2 revealed),
invasion disabled `u8`: 11 bytes instead of 10. The access generation does not change with this flag, because the AI does not read it.
Galaxy sections require version 66 and GC state encoding 27. Older project checkpoints are refused by their section version (no back-compat
before 1.0).

## Galaxy section 73 (WGA-517/518)

The AI perception component moves to version 6: it adds the ground-conflict stamps and the conflict-role stamps described under
`GALACTIC_PERCEPTION` above. A queued battle notice in the AI lane inbox also carries the invading and the defending player id
after the conflict planet. Older project checkpoints are refused by their section version (no back-compat before 1.0).
