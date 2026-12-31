# Particle burst capacity

The [particle walk](walks/particles.md), PS-18, sources independent burst
allocation from the debug build. For maximum age `A`, count `B` and interval
`I`, the native base is `ceil(A * B / I)` when `I <= A`, otherwise `B`.
Each emitter clamps its base to 5003 before dependent or every-vertex
multiplication. PS-19 confirms independent free slots: an exhausted emitter
stops admitting new births and does not recycle its oldest particle.

EAWR's automatic production bound now includes independent burst shape and
random mesh emitters alongside continuous emitters. A burst reserves
`trunc(B) * ceil((D + S) / I)`, capped at 5003 before summing emitters.
`D` is the effective maximum sampled age, bounded by freeze with admitted
prewarm as described in [particle lifetime](particle-lifetime.md).
`S` is one ordinary scheduling step, counted as 1/30 second, or a prewarm step of 0.1 second. An ordinary step is
0.03 second (PS-42 in [walks/particles.md](walks/particles.md)), so the reserve is a little larger than needed.
Whole-batch rounding and this scheduling allowance are deliberate project
policies for the current presentation scheduler, rather than native formulas.
They keep a boundary event from borrowing another independent emitter's space.

Each CPU system partitions its caller's explicit aggregate host budget at
construction into independent emitter reserves. The first pass gives each valid
emitter up to an equal share; the second distributes unused space in authored
order. Admission never borrows another emitter's unused slots. A budget smaller
than the number of emitters can leave some reserves empty; this is an explicit
host safety choice, not evidence for a native global ceiling (PS-20/U05).

The capacity plan exposes `native_requested`, `requested` including scheduling
allowance, and `reserved` after host budgeting for every emitter. Native base
uses authored maximum age and the continuous event interval or burst interval,
including the long-interval event-count branch. Base is clamped to 5003 before
parent and bound every-vertex multiplication. The scheduling allowance described
above follows the same multiplication order. Forward links resolve parent-first;
invalid links and cycles reserve nothing. Multiplication saturates before host
budgeting, without integer wraparound. Constant sampled ages longer than metadata
can increase the scheduling reserve; native requested remains metadata-based.

Stable draw slots and the PS-35 affine mask use each admitted emitter reserve
as denominator. Retirement returns that emitter's slot without replacing its
oldest live particle. Requested/spawned/dropped counters expose exhaustion.
Particle, free-slot, event and child-instance storage is reserved at construction
(for map effects only what can live at once, see below); steady root/trail/death updates do not allocate. Stable sorted particle IDs permit
parent lookup without rebuilding allocating hash tables each update. The retained
65536 child-instance limit is a separate project work budget, not a native ceiling.

For caller budget `H`, particle storage and free slots each have at most `H`
elements, event scratch at most `2H`, and child links at most `min(H,65536)`.
`reserved_memory_bytes()` reports their actual reserved payload bytes, excluding
immutable definitions, mesh data and allocator overhead. This also excludes the
per-instance every-vertex `mesh_vertices_` location array and `vertex_order_`
scratch array (16 and 4 payload bytes per vertex respectively on the validated
64-bit Windows build), not just the shared mesh geometry. Render streams reserve
at most four vertices and six indices per admitted particle, plus one pointer
when sorting is requested. Backend buffers/textures are additional and retain
existing backend allocation policy. No native scene-wide memory bound is claimed.

The synthetic seven-emitter explosion still requests 626 scheduling slots.
Contracts cover mixed dense/sparse roots, isolated bursts, parent/every-vertex
multiplication, host-budget partitioning, retirement and allocation-free dependent
updates. Caller sizing helpers remain conservative automatic budget recommendations;
they no longer determine which emitter may consume another emitter's space.

## Effects attached to the objects of a land map

A land map reserves for each attached effect what the effect's data asks for:
the sum of `requested` over its emitters (rate, lifetime, burst count, parents
and bound vertices, with the scheduling step above). There is no minimum per
effect and no fixed total, so a light that keeps one particle alive reserves two.
The map's own particle placements share `--eawr-map-particle-capacity` (8192) and
each grows to its own request. Before this, every effect reserved at least 256 of
a total of 8192, which left at most 32 points of a map; the rest were dropped
without a message.

PS-18 bounds one emitter and PS-20 found no scene-wide limit in the original
(U05, unverified), so the two limits that remain are project protection against
absurd or hostile data, not original behaviour:

| Limit | When it is reached | Load note tag (`EAWR-LOAD-1242`) |
|---|---|---|
| 65536 particles for one effect | the effect is drawn with that many, shared between its emitters | `particle-limit`, or `placement-limit` for the map's own particle placements |
| 1048576 particles for one map | a point that no longer fits is left out; smaller ones after it may still fit | `particle-budget` |

The heaviest land map surveyed (the base game and twelve mods) asks for 778477
particles, the largest single effect for 29975. An explicit
`--eawr-map-attached-capacity` or `--eawr-map-particle-capacity` stays a hard
control, and points it turns away are reported in the same way.

Three more tags of the same note name losses that have nothing to do with a limit:
`unprepared` (the effect cannot be prepared, or none of its emitters can be drawn),
`incomplete` (drawn without some of its emitters) and `missing-model` (an object of
a live battle whose model is not in the data, which may or may not be an effect).
A point left out as `unprepared` keeps its share of the map's limit.

The limits count the particles of every emitter, parents and children alike. Their
bookkeeping (events and child records of linked emitters) comes on top in proportion.

The reserve is a limit, not the memory taken. Its formula treats every burst as one
that repeats for ever, so an emitter with a single burst of four long-lived sparks
that leave trails reserves over ten thousand particles and can never have more than
a few hundred. The effects of a map therefore take memory for `stored`: the same
products with the number of bursts counted where it is limited (project policy).
Admission, slots and the PS-35 mask use `reserved` as before, so the particles are
the same. Should more live at once than `stored` says (children that outlive many
short-lived parents), the storage grows by half, up to the reserve, inside
the birth that needs it. If there is no memory for that, the births are turned away
as at the full reserve. The draw buffers grow in the same steps before a frame is
built; without memory the effect shows its last complete frame and tries again in
the next one. Effects of units and of the battle take their full reserve,
because their memory budget is counted from it.

Space maps keep their sizing (at least 256 per effect): their ambient fields were
matched with it, and another reserve changes which particles are born. An effect
with an emitter on every vertex of a mesh gets one reserve per vertex at least,
also on a unit (legacy EAWR-13548). There is no total for a space map, as the original
has none for a scene (PS-20); each effect is bounded by itself.

An effect out of view keeps PS-38: it saves its time up below 0.1 seconds and
builds nothing for the renderer. No distance rule was found in the original
(PS-41, unverified), so distance alone changes nothing.

The effects of a map all start in the same moment, so out of view they would all
reach that limit in the same 30 Hz sample, one in four. In a view on the
real-time clock the registry therefore spreads them (project rule, DEV-62): the
first step of an effect out of view comes one to four samples in, by its
handle, and every later one after the usual 0.1 seconds. Each sample then steps a
quarter of the hidden effects. No effect saves more time than before, and one that
comes into view still steps with all its saved time. Captures count frames
instead of time and keep the unspread timing, as do the effects of units and of
the battle.

## Effect admission and reusable ownership (legacy EAWR-4722)

Battle and breakoff effects use a checked authored capacity sum rather than the
former 4096-particle system budget or 256-live-effect gate. Native and scheduling
requests remain separate per emitter; the sourced 5003 base still precedes parent
and actual bound-vertex multiplication. Unsupported emitters, cycles, missing mesh
bindings and arithmetic overflow refuse the complete effect with a diagnostic.
Explicit-budget registry consumers retain their existing policy.
Valid bursting emitters whose authored batch truncates to zero keep zero reserve
and are admitted, including alongside nonzero siblings.

This admission policy is a project choice. It is not a claimed retail scene-wide
limit or retail memory-failure rule. Immutable shared definition identity selects
compatible CPU layouts. Release returns backend objects through the existing backend
cache and retains reusable CPU payload in stable release order. Each admission uses
a new monotonically increasing handle generation; old handles never address reused
storage. Reuse resets particle IDs, random seed (including zero), frame, scheduling,
dynamic settings, visibility, brightness and drain state. Binding-specific mesh
instances and mutated shape definitions are discarded rather than reused.
Partitioned updates and ordered backend publication are unchanged.
The developer stream-bucketing switch applies when a layout is constructed;
live and idle layouts retain that setting until evicted. Bindings passed to
definitions without mesh emitters are cleared before admission and reuse.

Reservations cover the measured reserved particle/free-slot/event/child payload
and reserved render-stream/sort/bucket payload; immutable definitions, allocator
metadata and backend allocations are outside that CPU payload figure. Growth reserves
its checked planned payload before construction and reconciles actual vector capacity
before publication. Pressure evicts oldest idle CPU layouts first when reclaiming
idle payload can make the request fit; impossible requests preserve idle layouts.
The same rule applies to reconciliation of extra actual payload. Admitted live and
draining visuals are preserved. Backend or CPU allocation failure rolls back all new
ownership; it is distinct from budget pressure and definition/arithmetic refusal.
No active effect is stolen and no emitter reserve is silently clipped into success.

The shared presentation budget interface can accept a cached platform provider.
Its default implementation accounts CPU payload without inventing a process-memory
limit. Production currently never sets an admission budget: it uses accounting only,
so pressure refusal and pressure-driven eviction are exercised by injected contract
budgets rather than normal game admission. Device/process probes and GPU reservations are explicitly unavailable until
the renderer owner supplies them; unavailable GPU bytes are reported as null.
No RAM/VRAM fit, capture, performance or 4GB-hardware acceptance claim follows.
The model-projectile admission ceiling is outside this change.

Registry reports count requests, admissions, refusals by reason, CPU allocations,
reuse/eviction, live/idle payload and high water, plus per-live-emitter native,
scheduling, reserved, live and dropped particles. Per-layout retirement totals
survive teardown and idle eviction. Battle refusal samples record
the event birth and lifetime once, with reason and byte demand; samples have the
existing spawn-log diagnostic bound and an explicit full flag. Current wanted
ownership includes admitted draining records; exact hypothetical drain duration
for a refused effect is not reconstructed from cumulative refusal counts.
Registry refusal diagnostic text is sampled once per reason, while counters count
every refusal. `effects_dropped` counts refused requests across budget, allocation,
definition and arithmetic causes; it is not a budget-only counter. Zero-valued
name-map counters are omitted. A refused contact show-reset keeps the stopped group
hidden and retries on a later visible sample without replacing its old handle.
