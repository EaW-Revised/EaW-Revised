# Land squad following and retained contacts

`LandMovement` is a land-only service beside `LandPathService`.
The terrain-backed tactical host calls it for land move/stop orders and owns
an optional land archive section, as described below. Space state,
checkpoints and replay bytes remain unchanged.

A squad owns one accepted L4 path and an ordered tracker. Members retain their
L2 company profile, locomotor identity, effective instance locomotion values and
forward/side slot offsets. Slot destinations are inputs from the placement and
formation adapter, rather than independent per-member searches. Path failure
cannot install a route or consume an order. Replacement requires the path's
start to match the current squad center.

The caller supplies seconds per admitted simulation step. Parent motion first
produces immutable squad proposals; members then write disjoint proposals in a
second barrier of `land-member-proposals`. The ordered commit visits members
by ascending object ID and publishes a complete L1 occupancy snapshot while
preserving unrelated scenery. Both proposals and the L1 commit must succeed
before physical state or the logical tick advances. This is the standalone
integration seam for LR1-03/D5: ordinary movement runs once before late contact
and coordinator work. It does not invent a second movement turn after contact
publication.

Member speed uses LR3-14/15: the inclusive one-unit longitudinal deadband,
linear lag blend over ten units, quadratic overshoot blend, current maximum
clamp, separate acceleration/deceleration and zero requested speed while
turning. Lateral steering clamps the error/10 contribution to half. Facing
uses a shortest wrapped yaw error and the instance turn budget (LR13-23).
WLPA-30 supplies parent slowdown beyond rear extent plus two units. Static
cell/footprint validation covers crossed cells, including conservative diagonal
corner rejection, before positions are committed.

Walk start/stop, turn, deployment and undeployment remain explicit member
states. `LandMotionGates` supplies start/stop/turn almost-finished predicates,
permitted stop points, attack-animation movement admission, turret alignment
and deployment completion. Animation transition/deployment frame inputs also
round trip. These are deterministic caller inputs, not wall-clock or guessed
clip durations. The R13-17..21 asset/animation adapter and full stride-aware
stop-velocity policy remain integration work; this service represents their
gates without claiming a complete animation player. Deployed movement and
terrain body pitch/roll are outside this first following service.

Start transition (legacy EAWR-6115, EAWR-6277), LR13-17/24. In the debug build a walker advances physically during
`MOVESTART`. The almost-finished test switches the animation state to moving. A stationary walker begins at
zero speed, then approaches the requested speed on each physical step. In a Naboo observation, the AT-ST
and AT-AA both began translating within the first third of a second and built up speed over several more steps.
The AT-AT pivoted before accelerating. Once admitted, a single walker follows its turning
body during the opening stride, including on the first leg of a routed move. A body beside
the return leg cannot redirect that outward step back along the route. A zero-speed
forward step spends no moving yaw. During the start and end transitions the available yaw
scales with the fraction of top speed. A moving stride between those transitions has the
full turn budget from the tick the start gate opens, even below top speed.
During alignment after braking, the viewer holds the last playable pose of the selected
stop region. In two Naboo scout recordings the fourth order at tick 540 led to the same
plant at ticks 562 and 563. Travel resumed at 563. The opening pose contributed one sixth
at 564 and fully replaced the stop at 569 (WLAN-04/06, seven-bone fit). Without a preceding
stop the walker can line up on the opening step. The last brake ignores sub-progress position error for
heading selection, preventing a one-frame turn as the feet come to rest. A path turn, deployment or other independent movement gate can still
hold translation. An externally driven profile without a clip clock retains its explicit start gate.

The debug build uses the first start variant's full frame count N, the effective maximum speed V per logical
frame and the movement animation speed scaled by model size A. The speed increment per logical frame is
`V^2 / (N * A)`. The adapter converts this to world units per second squared. A generic team applies the
ramp to each walker. A single object's path tracker follows its own ramp so it cannot race ahead of the model.
The adapter retains its ordinary acceleration fallback for missing or unusable clip data.

The member's `transition_frame` counts elapsed start steps. For a stride-driven walker with
a stopped turn rate, the opening takes a physical step when requested. Subsequent visits
see the previous clip sample. The finishing threshold for N stored frames at scaled playback p
is `N - 2 - p` clip frames (LR13-17). Convert the nonnegative threshold to logical ticks at
clip FPS times p, round up and add the initial step. At 30 fps with 61 samples and playback
72/35, this gives 29 opening steps. The next step uses ordinary speed control, full moving
yaw and the saved MOVE playback rate together. A published `start_almost_finished` can
open that gate earlier. Other profiles retain the separate authored-speed wait.

The retail stop transition is documented in [LR13-18, debug read ER13-17](../research/land/R13-land-locomotion-animation.md).
For a walker with MOVE and a contiguous set of MOVE_END clips, the land binding reads the playable
frame counts and frame rates. Each stride step uses the effective top speed divided by the scaled
movement reference, converted from clip frames to logical ticks. During `MOVE` the saved phase
and viewer interpolation both use the larger of the speed fraction and the fraction of yaw
spent on that tick (LR13-09/24). The stop selector divides the cycle into whole-frame
regions and accepts an offset up to and including the active playback step. The checkpoint
keeps that step with the cursor, so a slow turn across a boundary still counts after a load.
An interrupted start goes directly to the first end clip. The first end clip supplies the
path braking horizon. A pivot uses the authored stopped turn budget when positive. It leaves the
start clock at zero until the body finishes turning.

On a single walker's final leg, the remaining travel is the distance along the
current facing to the perpendicular through the goal (LR13-24, debug build) (legacy EAWR-13900).
A walker heading away has no forward crossing yet. After crossing, it keeps its bearing
while finishing the stride. This lets a broad arc end beside the order point even when
the lateral error alone exceeds the braking distance.

An active MOVE inside braking range holds its speed until the next stop region, subject
to external limits, even within one step of the marker (LR13-18/25) (legacy EAWR-13900). An earlier
waypoint or the absence of lateral correction does not change the footfall. The first
stop step saves the incoming speed. The body then sheds speed each tick and
can pass the last node, subject to terrain and contact admission. The order finishes on the
last physical step. At brake entry the discrete coast can be half a step shorter than the
continuous braking distance. If that would leave the walker short of the goal it retains
entry speed on the first brake sample. Temporary paths and formations retain their own endpoint rules.

Land state writes the walker records (version 29) after the ongoing effects and the
melee duels (version 30), and before the Force-disable stamps.
Live members follow movement roster order, then detached
occupants follow garrison entry and member order. Both counts come from the earlier
rosters. The reader rejects section 28 before it attempts to read these records.
Each walker saves authored pivot durations, its committed step and the turn-only
flag. Opening and exit poses hold yaw. A full, half or quarter step owns its
direction and rate through the step boundary. A chase turn ends at rest, while a
travel order can leave its exit pose directly into the first translating sample.
On a direct leg the authored side-error range governs the return to the line.
The final stop retains its entry heading even when the body passes beside the goal.
Only a replaced order runs out the old stop: a walker that a contact held for one visit walks on.
A lone walker shares its container's rounded step only while its hull faces that step within one turn
sample. On a contact route or at a corner it keeps its own step. In the original's
open-ground AT-ST trace, reversal included, no step was more than 1.7 degrees off the hull. A contact
route has not been captured.

Final approach or loss of the walking request selects an end region once. The movement cycle is
divided equally across available end clips. The walker carries the within-region frame and holds
its entry velocity. The end clip plays at the movement multiplier even on a slow approach. A new move can
interrupt the stop. The live feed publishes the chosen variant and frame, including after a
checkpoint restore. At rest the last frame releases the walker to idle. Exact admission edges,
turn interruptions and braking distance on uneven terrain remain open (U-LR13-02).

Without the clip set the previous external gates apply. The view selects a standing stance when
linear and turning stride are both zero. Standing fire follows [UA-04](unit-animation.md).

In the 3 December 2026 stock FoC Naboo capture (30 fps, evidence under
`out/ls/retail-9224/stop-restart/`, `matched.video.mp4` and `orders.json`), the AT-ST finishes a step after
Stop. Both feet are planted by frame 658 and remain in the standing stance at frames 690 and 845.
Two position reads during that hold agree at (3475.8, 2931.7). The walker turns and moves on the next order
(frame 940).

Yield, recovery, dropped and reached are distinct order states (LR9-07/08).
Recovery accepts a strictly increased progress observation for the retained
blocker identity; elapsed frames never recover or drop an order. Pair contact
qualification and temporary routes are described below. A path's last tracker alone is insufficient
for reached: every member must settle at its slot and stop.

The service publishes each member's cell membership with zero additional restriction
bits; members do not become static pathfinding obstacles to themselves or
their own squad. Swept pair admission and copied local-path exclusions own
dynamic collision restrictions. Static
scenery restrictions remain effective. No zone flood fill is called during
movement. Proposal and membership buffers retain warmed capacities. Typed
`Checkpoint`/`from_checkpoint` includes every authoritative field; derived
partition/order buffers are rebuilt on restore.

`land_movement_contracts` covers obstacle following, slot settlement,
1/2/4/8-worker and reverse-partition equality, arbitrary-tick checkpoint
continuation, speed boundaries, animation gates, explicit yield/progress/drop,
and warmed heap allocation. It prints a synthetic 882-member stress timing for
each worker count. This is a service microbenchmark, not the session
`--serial-profile` harness. Its zero-radius members skip swept-pair checks and
its timed loop omits contact service, so these numbers are not comparable to
the radius-one session profile below.


## Late contact service

The standalone caller invokes `service_contacts` after ordinary `step`, with an
explicit synchronization frame and copied `LandContactSettings`. The settings
keep prediction seconds, minimum prediction distance, complexity quota and
reset interval separate; no stock defaults or unit-name list is substituted.
LR1-09 orders quota reset, retained immediate contacts, scored requesting
contacts, resolved-contact cleanup and finally discovery from committed L1
occupations. A duplicate or older synchronization-frame call does no work.
Discovery visits ascending member IDs, reads immutable poses/occupancy, and
writes disjoint per-member lists in `land-member-proposals`; ordered reduction
retains canonical member-pair identities. There is no second physical turn
following a late installation (LR1-03/D5).
Retained pair subtypes refresh from the live moving/stopped inputs before any
dispatcher runs, so a stopped pair can become a moving/stopped maneuver without
losing its canonical identity. A subtype change resets maneuver qualification
to the new dispatcher's initial state and counter 30; progress baselines refresh
on every visit, including states that return without searching.

`LandContactKind` separates terrain, stopped/stopped, moving/stopped and
moving/moving dispatch. `LandContactState` retains the LR3-08 / WLPA-56 state
inventory. Implemented producers cover initial, resolving, resolved,
unresolvable, retry-later, path-around, existing-path, pass, follower-speed,
same-direction-speed, offset-exchange, deadlocked and recovery. Stopped pairs
retain retry-later without inventing a repush distance. Repulsion, attack,
infantry-push and no-action remain named states for qualified later producers;
listing them does not claim their complete retail branches are implemented.

LR3-09 prediction is rechecked before maneuver choice. Compatible distinct
same-formation slots keep their offsets; incompatible slots choose follower
speed roles by longitudinal slot order and member ID. Same-direction pairs
cap the trailing squad to the leader's maximum speed. Opposing pairs choose
primary by collision class, formation length, higher first-member ID, then
lower maximum speed when both formations are unavailable (LR3-10). Ordinary
path-around routes the yielding actor; pass and deadlock escape route primary.
Pass admission, offset compatibility, path acceptance, collision lock and the
two escape-direction admissions are explicit instance inputs. A body that
scatters from a crusher has its own row here (LC-110..112): only that body acts, the
crusher is never stopped or slowed. Attack decisions are outside this service.

Repulsion eligibility (WLPA-82): the moving/stopped repulsion of WLPA-57/60/81 applies when both members'
authored collision class is Infantry or Bike; the object kind is not read. Any other class keeps the
path-around response. The class is the one carried on the member profile (WLPA-73/74); no state is added.

Soft moving infantry pairs (WLPA-83): two moving members of different squads whose authored class is Infantry or
Bike are stateless. Opposed or crossing pairs create no contact row; their members pass through each other while
the member avoidance of WLPA-59 steers them apart (the neighbours come from a spatial index of the committed
positions), and the swept pair guard does not veto them. Same-direction pairs keep the swept hard veto and the retained follower speed
cap. Vehicles, large vehicles, giants and unclassed members keep the hard guard and the maneuvers above.
The proposal phases and the pair guard visit the contact rows that touch a member (a per-step adjacency over
member indices), not every retained row. `LandMovement::last_step_work` reports retained rows, row visits and
pair-sweep candidates for the work-count budget test. No checkpoint field is added.

Team slots (WLPA-84/85/86): a container team's members stand in rows behind the container. The slots are laid out when
the squad first moves and again whenever the path heading leaves the last mapped axis by more than dot 0.99, so a
squad re-forms for every path turn. The squad phase stages the new slots for its own members; the member phase of that
step already walks to them and the ordered commit stores slots, mapped axis and rear extent together, so the WLPA-30
gate uses the new rear extent from the next step. A squad's order is `reached` as soon as its parent arrives; its members
keep finishing passive slot recovery afterwards. A company spawns as one rows layout per squad, one squad cell after the
other along the side axis; the first squad's parent (the row-0 member nearest its layout centre) stands on the entry point, as the
first squad did before the rows layout (a layout that started at the entry moved it 17 units into a wall corner on Naboo).
Deviations from retail for the squad cohesion work (legacy EAWR-5163), each with its reason: moving Infantry/Bike pairs are stateless instead of the repulse
contact state (WLPA-83, saves the contact scans); only the Rows arrangement exists, the Dartboard arrangement is
not implemented (WLPA-84, rows give the same footprint without run-time sampling); the container order completes on
arrival as retail's does (WLPA-85, verified in the debug build); the spawn layout is ours (WLPA-86, retail's is not traced).

Requesting contacts sort by ascending distance score, with canonical object
IDs supplying a total-order tie break. Distance is the alternative planner's
explicit score, not a claim to have recovered every retail virtual score.
Admission is strictly `spent < quota`; zero and equality refuse. A refusal
retains ordinary state service and is separate from a completed no-route.
Reset interval below two clears each admitted late invocation; other intervals
clear only at synchronization-frame residue zero (LR3-01/06/07).

L4 searches receive copied hard counterpart cells and soft other-mover cells.
The first pass excludes soft collision cells; fallback permits them while
retaining hard exclusions. Each attempted pass charges the entire cell graph
before checking maximum speed, including zero-speed attempts (LR3-02/03).
An admitted request, including role alternatives, is not interrupted or gated
again internally. The ledger uses alternative cell-graph node counts, separate
from expansion work; it does **not** treat authored retail visibility-graph
node quotas as numerically equivalent performance limits. Graph building and
search remain synchronous event work, not a universal per-frame search cap.

A temporary result needs more than one node, subtype admission and compatible
locks before installation. Base path, temporary path, contact identity,
tracker and destination remain separate. If the counterpart occupies the base
destination, the alternative planner selects a lateral temporary endpoint
using grid pitch and the pair radii, then resumes the retained base tracker.
Finishing that lateral path cannot mark the base order reached. Search success,
installation and later observed motion are independently retained (LR3-13).
Another contact involving an already-routed squad observes existing-path rather
than replacing its lock. A Stop or other drop invalidates related contacts
and routes (WLPA-45). A replacement order keeps them: a squad on a contact
route keeps it under a new order to the same end, and a moving pair routed
round the re-ordered squad restarts two ticks later (WLPA-105). A re-order
no longer ends a deadlock escape stand; a Stop still does. No zone-cache
preparation runs in either movement phase.

LR3-11 deadlock tracks remaining qualifications, initially/reset 30, and a
recorded pair member. A qualified visit requires valid pair inputs, no observed
pair progress, assigned speeds below positive acceleration thresholds (0.05
when nonpositive), and collision-modified speeds below those thresholds.
Nonqualifying visits preserve the counter; elapsed frames are never an input.
At exhaustion, LR3-12/13 counts only retained moving-pair deadlock sources.
Exactly the counterpart permits escape: primary may move and the counterpart
stops, including when the queued-search quota denies new ordinary requests.
The first qualified escape retains that ordinary-service exemption. After a
failed escape, subsequent attempts join the scored quota queue, with the retry
admission state retained through checkpoints. This alternative-planner work
bound prevents repeated full searches on every unchanged stalled visit; it
introduces no elapsed-time timeout or invented periodic retry clock.
Facing difference of at least a quarter turn selects the opposed escape
admission; aligned and opposed options are retained distinctly. Recovery keeps
its temporary tracker and speed roles until completion or invalidation.

On a failed moving-stopped retry (WLPA-70, WLPA-97), the two dynamic
footprints can close every neighbour of a single hard vehicle's start.
The relaxed pass can leave that overlap on a straight leg to an open
centre within three cells on each axis. The leg must clear the terrain
and other bodies, allowing a touching pair to separate. The planner
minimises leg length plus straight distance to the goal, breaking ties
in row order. Other parked hard containers still in contact with the
mover also close centres along the detour, but only centres nearer to
them than the destination's own cell. A vehicle parked beside the
destination therefore refuses no detour: only the blocker's cells decide
whether the destination is taken. This is a project choice within the
existing two search passes.

Every holding contact ends (WLPA-97), and every pair the sweep holds owns a contact
row, also where the prediction (which stops at the next path node) misses it. A failed resolution attempt is
remembered on the row until real progress (a body a cell pitch closer to its
goal than at the last failure; a nudge is not enough); entering a deadlock keeps
the failure and escapes at once (the first escape stays ordinary service), so the
first escape that fails after an earlier failure takes the terminal rung. A terrain contact, or
a mover against an idle body it cannot cut short, path around or push, ends that
move where it stands: an idle body is never walked through. Every
other pair takes no-action: no maneuver or speed role, the pair sweep stops
holding the two bodies against each other while both move (an idle no-action
pair stays held apart), and the soldiers steer as in repulsion until the pair no
longer meets. A friendly or neutral soft pair keeps WLPA-57's repulsion
fallthrough. A deadlock with several sources, which
has no escape, counts one failed attempt per retry count; a failed escape and a
released escape route keep the row deadlocked. A terrain detour that another body
holds is no failed attempt while the search budget lasts, nor is a terrain search
refused because the squad walks the route of another contact.

Physical pair guards evaluate relative swept proposals in a partitioned phase,
then stop blocked members and parent trackers in ordered commit. A current
overlap may separate, but a new movement cannot deepen it or cross through the
other proposal. WLPA-60 qualifies one infantry exception (a stop-gap until the contact selector reads the authored collision class that members now carry, WLPA-73): a moving/stopped
pair of Infantry/Bike members is soft for the active mover's dynamic sweep, with or without a retained repulsion row
(the peer's squad order not active, a reached squad counts as idle; WLPA-87: the row used to be a witness, and a company spawned in adjacent squad cells then froze at its first step into
a neighbour cell, which stalled the Naboo stock move and combat witnesses). Its local avoidance,
terrain/animation gates and idle peer pose remain effective; all other pair guards
retain the conservative rule. This bounded exception follows the inspected retail
member displacement chain, which writes its proposed XY position without a
dynamic pair-sweep veto. Canonical contact lookup is performed only for a proposal
that would otherwise be blocked. The conservative alternative-cell-planner policy does not
claim retail multi-contact arbitration is fully recovered. Buffers retain
high-water capacity: ordinary warmed motion, retained state service and
discovery allocate no heap storage. New contacts and route-search/install
**events** may grow retained storage; a search allocates its owned request and
result while the L4 arena reuses search scratch.

WLPA-68/79: a path accepted while the squad is not moving first puts it in a saved
walk-turning state (the parent rotates at the slowest member turn rate with no
translation; a squad with a non-positive member turn rate never enters it). Members
mirror the state, and slot correction or avoidance steer facing without zeroing speed.

WLPA-88/89: a lone walker redirects from its current position. The outgoing step
of a direct walk finishes before the new arc begins. A replacement
move order given to a team container that is translating along its own path
does not drop the order. The squad keeps walking while the new path is searched from
the nearer of the current leg end and one second of travel (`land_reorder_lookahead_ticks`).
The old route is cut at that anchor. A result arriving in time is spliced behind the squad
(`splice_path`); a longer search leaves it stopped at the anchor until it can turn in place.
The corner at the splice keeps the walk when it has turn speed (WLPA-89, WLPA-90); a
corner below an authored minimum falls back to the old start: the order is dropped, the
path is searched again from the squad position and the squad turns in place (WLPA-68). A
standing start, a turning, yielded or recovering squad, a squad on a contact route and
a generic-team squad take the old route unchanged.

WLPA-90/91: a squad on its own path turns toward each segment at its slowest member turn
rate while it walks. Until its heading is within one frame's turn the speed is capped at
the corner's turn speed, the smaller of `w d / (2 sin theta)` and
`clamp(d / 2, 20, 100) w / (1 - cos theta)` (w the turn rate in radians per second, d the
segment length, theta the corner angle), over the top speed; a corner below the authored
`Min_Speed_Fraction_For_Turn` has none and the squad stops and turns in place. The speed
also never exceeds the speed that brakes at the squad deceleration to the next corner's turn
speed or to a stop at the path end, so a squad reaches its destination slowly. Position stays
on the path polyline and does not round the corner yet (speed and facing only); the speed is also scaled
by the cosine of the heading error, so a body never runs along the path against its facing. A single object (no team container) walks
off at once when its first heading error is within one frame's turn or within the move-start
angle; the team container always turns in place first. The first corner of a path is
measured from the squad facing when the path was installed; both that heading and the
splice-anchor flag are saved (land section version 10; version 12 adds the formation lead, slot and pending formation orders, LMF-01..LMF-08).

Walking departures (WLPA-90/91, LR13-24/25) (legacy EAWR-13900). The debug build limits the
effective length for a positive minimum turn fraction to `2 V |sin theta| / w`,
where V is top speed. This shortens the length in the deviation bound without
moving the destination. A single stride-driven walker with this minimum uses the
same fit at admission, at a splice, during a pivot and on departure. A factor below
the minimum requires alignment within a single turn step before walking.
The opening ramp is exempt. On the measured long reversal the first 29 steps accelerate,
then the next five average 0.4154 units per tick. During the moving arc the
walker approaches that speed along its facing and keeps its full yaw budget.
The deceleration is the full-speed stop rate times the square of the current
speed fraction, with the fraction floored at three quarters. The debug build
uses the retained entry speed once a stop clip starts.

The original RaW 1.5.5 walker on Endor Rocks turned at about 0.468 degrees
per tick while travelling 0.102 units per tick on a long rearward departure
and 0.084 on a moving reversal. The latter was still moving at tick 900 and
settled at 1210. The simulation applies the walking cap on direct turns and
on the first leg of routed departures with a positive minimum. The routed swing
stays on the hull through the handoff, subject to terrain and contact admission.
On alignment with yaw to spare, the saved first-corner reference becomes the leg
bearing. A later steering correction then sees a straight continuation even after
restore. A replacement under a held route gets its own heading. Merging short legs and reducing
speed for an obstructed arc remain outside this rule. The original recording
contains positions only. The three-node reversal checks the same turn with
a subsequent leg in a simulation snapshot. Endpoint selection and contact
with stationary units still affect the comparison near the dwelling.

All settings, quota epoch/charge, contacts, counters, roles, locks, speed limits,
blocked terrain target and ordinary/temporary trackers are typed checkpoint
fields. Restore validates canonical identities, states and trackers and rebuilds
scratch only. The new `land_contact_contracts` covers quota equality/reset,
two-pass accounting, zero speed, deterministic role choices, prediction recheck,
terrain and stopped-pair dispatch, lock rejection, dynamic-cell search restore,
qualified deadlock escape and moving/stopped passage. An eight-squad,
sixteen-member chokepoint run compares trajectory traces and full checkpoints
on 1/2/4/8 workers, reverse partitions and seven restore boundaries, printing
per-worker timings. `land_movement_contracts` additionally measures the warmed
retained-contact hot path for heap allocations.

## Remaining qualification

U-WLPA-1 still owns exceptional maintenance-counter resets, first/load service
rank and the session's authored collision/approximation countdown adapter.
This standalone late service does not claim LR1-14's periodic discovery clocks
are session-wired. U-WLPA-3 retains full arrangement/stride normalization and
first-pose qualification. U-WLPA-6 retains virtual policy/score producers,
authored repulsion eligibility and remaining repulsion branches, attack/infantry-push,
retained stopped-pair lifecycle alignment, full failed-escape reset/retry closure,
locomotor-lock lifecycle, retail save-load reconstruction and multi-source
arbitration. LR9 crowd outcomes remain capture targets; the synthetic choke
proves deterministic service behavior, not stock-unit gap thresholds or a
bridge capacity policy. Crush, viewer and AI remain outside this change.

## Tactical movement host

`TacticalContent::land_terrain` admits the land-only session host when the caller
also supplies the occupancy Clear bit and effective company/member bindings.
Without terrain the existing provider-unavailable diagnostic remains. Company
roots in the setup expand through `plan_land_company`; failed type creation or
L4 placement removes only that member before grouping survivors (LC-01..03).
The team speed is the authored team maximum (LC-06), supplied independently of
member locomotion values. Placement gives surviving members parent-relative
slots using authored formation spacing. The current host lays those slots in
a sideward row; this is a remake sandbox policy, not a recovered retail slot
layout. Direct objects use a one-member coordination host. Setup identity and
the same expansion inputs reconstruct the initial roster on replay.

The host accepts squad move and stop commands. One L4 request belongs to each
squad, with the common authored movement mask and formation width. Remake
policy constants allow 4096 search work per tick and 256 work per admitted
slice, independent of measured time and worker count. The scheduler's quota
and possible single-step overshoot keep their L4 meanings; these units do not
claim equivalence to retail graph work. Path results commit in ascending squad
ID. LR1-03/D5 orders `land-path-slices`, partitioned
`land-member-proposals`, late retained-contact service, then
`land-occupancy-commit`. Late contact installation never invokes ordinary
motion a second time. Occupancy reduces objects in ascending ID; partitioned
`land-publication` copies committed poses into the session snapshot. Every new host
member and phase is guarded by the land domain; the space phase sequence is
unchanged.

Section 18 version 1 carries the terrain identity, occupancy, searches,
movement and contacts. Its payload contributes to land canonical state only;
space checkpoints omit it. `land_session_contracts` compares final state,
checkpoint bytes, replay and direct restores across 1/2/4/8 workers and reverse
partitions and prints an 880-object stress profile with nonzero member radii
and contacts enabled. Disjoint wall scopes report path slices, member
proposals, contacts, occupancy commit, publication and the serial remainder;
these diagnostics never control simulation work. The initial profile measured
303/149/79/50 ms per tick at 1/2/4/8 workers. Swept-pair checks and contact
discovery currently scan all pairs; a separate optimization will address the
16.7 ms target at six workers. `land_session_stock_map`
runs synthetic companies against one decoded installed land terrain field.
Start markers, ownership/lobby building, combat, land AI and multiplayer remain
separate adapters. Authored collision/approximation countdowns and animation
producers remain the qualification seams listed above.
