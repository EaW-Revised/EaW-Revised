# Land combat slice

The first land shooting slice binds the authored land member profiles to the shared
weapon, projectile and damage services (LC-26/27/30, LC-33/34, WWP-20, LR2-02/12/15/16).
Move, Stop and Attack are the supported orders. Attack names an owned squad and a
living hostile member, structure or squad. Its living members copy the order. A refused
replacement preserves the previous order and path. AttackMove and Guard remain refused.

Movement publishes copied member poses before combat. A partitioned target phase
selects each squad's ordered target or a nearest hostile member inside the leader's
authored planar attack distance plus target geometry; equal distances use entity ID.
Partitioned member weapon service reads the shared choice. Ordered commits assign shot
identities and deliver the existing shared direct and blast damage. Live shots begin
flying on the following tick. Terrain contact truncates a flight before blast recipient
preparation; an object wins an exact tie. A terrain/water terminal publishes one
projectile-expired event with ground-contact reason 6, at that contact, and detonates
through the shared blast service once.

### Autonomous weapon reach

LC-27/29 and LC-31 through LC-33 use one eligibility check for new and held
targets, before priority or stickiness. Within the leader's effective attack
distance, an armed leader or standalone shooter needs one live automatic
weapon that passes deployment, attack and ability modes, category, range
and arc together. An unarmed leader can still select for armed squadmates.
Ordered attacks bypass this reach check. Fog and the modal holder's form
and category permissions still apply. The order can outlast a closed gate.
The [LC-31 launcher exception](walks/land-combat.md) previews the deployed
gun for tracking while packed. An explicit attack must also pass weapon
reach to start deployment. Firing always reads the physical phase.

The body turret's minimum uses planar centre distance. A mount uses its
own minimum from the firing midpoint to the pre-lead aim point. Both
boundaries are inclusive, with target radius added only at maximum.
Mount fallback aim also uses the shared spatial search. A preview uses
aligned turret geometry, so turning and recharge can finish while holding.
Any reachable body target bone suffices. Actual aim selection, lead, scatter
and release remain with shot service. These are unverified adapter choices
while chase and hull turning remain open. Dropping an unsuitable hold
does not advance the next scan (LC-30).
### Land object turrets

An object gun with `TURRET` in effective `LandBehavior` or `Behavior` uses
the shared ordinary turret service (LC-32, UA-05, WWP-17). The land model
supplies the pivot, optional barrel and numbered muzzles. A missing barrel
leaves pitch on the pivot. An unresolved pivot or missing drive speed leaves
the existing body gun usable without a readiness gate. Turret diagnostics
do not remove a building's obstacle geometry.

A land type with `POWERED` in `LandBehavior` or `Behavior` enters with a full
`Energy_Capacity` pool ([EN-01](space-damage.md#energy-pool)), and its object
gun draws the projectile's energy cost from it
([EN-05](space-damage.md#energy-pool)). Stock tanks and anti-vehicle turrets
pay 5 to 10 a shot, so without the pool they never fire.

A squad leader with only this gun skips autonomous targets below minimum
range. Standalone buildings with only this gun use the shared immobile reach
test. Ordered attacks keep their requested target. Each gun tracks the live
hostile during recharge, waits for alignment and launches from its rotated
muzzle. A direct checkpoint restores current and desired angles, target,
readiness and return-to-rest timing. The shared yaw and pitch limits default
to 360 and 180 degrees (WSW-45). Limited-arc hull turning, deployed limits
and lob-specific pitch remain open.

### Land weapon mounts

A land body resolves its effective `HardPoints` list even when it has no
`Projectile_Types`. Ordinary automatic guns retain their XML indices. The
shared combat table visits those guns in list order, then the body weapon
once. Repeated links to the same mount keep only the first gun. Distinct
mounts may share a projectile. Each uses its own fire bones, range, cone,
category restrictions, timing and scatter. Attached turrets use the shared
bind frames and turret service. Missing links, incomplete shots and unresolved
named muzzles leave the affected slot inert.

A placed obstacle can supply damageable parts even without a build pad
or script. Its host supplies the links independently of any geometry proxy.
A host with positive `Tactical_Health` and an `Is_Destroyable` part uses
the shared durability table in original slot order. Duplicate and missing
links keep their indices. The land health multiplier applies to part health.
Only targetable parts with a resolved attachment supply aim points. A squad
can direct an attack at a hostile member or structure and its zero-based
slot. Squad wrappers have no shared slot index. An invalid or destroyed
selection leaves the prior order intact. If the selected part falls during
fire, shared targeting resumes normal aim selection on the host.

Attached collision geometry follows the slot. On a host with meshes,
direct hits follow the first matching `Collision_Mesh` in slot order.
An unnamed mesh routes to the hull. Box-only hits use the aimed slot
(DG-11, DG-39). Shared damage disables destroyed guns, drops the
shield when the last generator falls and journals part loss before any
resulting host death. `Should_Be_Destroyed_When_All_Hardpoints_Destroyed`
uses the shared default of true. A false value leaves the hull standing.
This binding adds no repair, recharge or named ability service to land.

The world UI uses the hovered body's visible equipment, including on a
member picked through a squad. It requires the resolved aim slot, living
part and visible socket. Attached models also require a submitted surface.
Their markers follow the bind socket on the drawn hull, while inline
equipment follows the posed bone. A hostile reticle order names that body
and slot. Selection and ordinary hull clicks keep their original root.
The shield bar for an equipped body follows its published online state.
Destroyed parts lose their targets and use the shared attachment and
damage art gates. A damageable mounted model with a resolved bind socket
can also shed its authored `Death_Breakoff_Prop`. The viewer requires a
composed attachment and drawable prop with `DEBRIS` in `LandBehavior`
and a `Land_Model_Name`. An ordinary gun, preview, death clone or missing
mount cannot supply a breakoff.

The viewer uses the shared BP-30 through BP-37 presentation rules for
motion, fire, lifetime and expiry. A visible loss uses the event snapshot.
A hull kill uses the preceding snapshot and sheds each surviving part
once, excluding parts already lost or hit in the kill tick. The camera
does not determine admission. Losing sight of a flying piece ends it and
its fire without an expiry explosion. The detached model has no commands,
pick target or simulation state. In a land report, compare
`land_population.hardpoint_attachments` with `breakoff_props.spawned`
and `land_live.submitted_breakoffs` to distinguish a mounted surface
from a submitted detached model.

An automatic turret on a hull with no parts publishes its mount index and
pose in `hardpoint_turrets`. Its availability follows the weapon mode without
indexing a health slot. It cannot accept a manual target. Direct restore
checks the saved turret state against the weapon flags before publishing the pose.

The live viewer applies published body angles after sampling the current
clip. Inline guns share that hull pose. Each attached gun turns from its own
bind pose at the authored attachment frame. Only surfaces with a skeleton
receive those bone transforms. A reinforcement's death clone uses its own
clip and drops live tracking. Land turret reports omit hidden units and
clear unseen target IDs. For submitted surfaces in
`land_population.object_turrets` and `land_population.hardpoint_turrets`,
`local_forward` is the posed turret bone's local +X, independent of hull
turn. `forward` uses the world frame of the visible muzzle when bound, otherwise
the driven barrel or turret. These are skeleton directions before projection.

Shield generators, ability links, special weapons and manually assigned
guns supply no automatic fire here.
The holder's active `ROCKET_ATTACK` slot selects the mount's `Fire_When_In_*`
flags and the body's independent `Fire_Weapon_When_In_*` flags (WLAB-18).
Deploy holders gate body and mount fire by deployment state (LC-31). Binding still
defers a mount restricted to one deployment state unless its body weapon has
the same restrictions, so complementary mobile and deployed mounts stay unbound.

The existing partitioned weapon service and checkpoint weapon records cover
these slots. Content identities and shot sequences can change for affected
land rosters. No new land command or checkpoint layout is required.

### Naboo tank fire

`LandLiveGpu.test_naboo_tank_turret_fire` isolates one stock T2-B or T4-B
opposite a stock AT-ST by changing the starting rosters and spawn markers.
The walker starts across the tank's facing, inside the gun's range. One run
leaves acquisition to the tank. The other issues Stop and then Attack before
the next automatic scan. Both require a stationary hull, a turning turret,
a body shot and a later hit by that member on that walker.

At step one, `land_live.pose_trace` samples the turret and first body shot
of each visible member from the latest snapshot. The shot carries its own
event tick. The case checks the posed bone directions and retains paired
stills one displayed frame after the early and firing poses, since capture
reads the previous viewport.

### Open questions from the first shooting slice

The following choices remain unqualified retail questions. Their named constants in
`session_land_combat_internal.hpp` are replaceable seams, not retail equivalence claims:

- Q1: the first living member chooses one target shared with its squad. A squad named
  as an attack target resolves to its nearest living member. Full land priority-set,
  target replacement and special-attack branches remain outside this slice.
- Q2: LC-30 supplies a one-second scan interval plus keyed jitter up to half a second.
  Candidate ties use stable entity IDs; retail player/candidate order is unqualified.
- Q3: idle units do not chase. Out-of-range Attack retains the order and emits a
  diagnostic explaining that the player must move into range. No automatic path is
  inferred from the space order service.
- Q4: death frees movement/contact and occupancy state immediately. Surviving slots
  retain their offsets. Empty squad roots, requests and pending searches are removed.
  Corpse/death-clone selection and persistence belong to the presentation follow-up.
- Q5, land bolt launch presentation deviation (WWP-47). Ordinary object weapons
  launch in the simulation from the authored bind-pose muzzle in the member transform.
  On the firing frame the land viewer draws the bolt at the selected barrel's animated muzzle.
  Over the first flight segment it interpolates to the next simulated position. In the stock
  stormtrooper trial the animated rifle differed from the bind point by 10.9 to 15.2 world units.
  The simulation uses its original launch, travel time and hit tests. Without a resolved pose
  the bolt follows the simulated path throughout. Contained shooters retain LC-103's host origin.
  A preview from the newer snapshot cannot pin an earlier clip's muzzle for the firing tick.
  The first segment samples the firing root even when the viewer skipped that tick.

  For ordinary infantry body weapons, the viewer turns toward the visible combat target.
  A firing step uses the actual shot bearing, including lead and scatter. The model's
  forward direction is -Y. For an attack pose or moving shot, the viewer accounts for
  the selected muzzle's forward-facing +X axis after clip blending. The root turns
  once per logical tick by at most the member's turn budget. This presentation uses
  `Stopped_Rate_Of_Turn` when authored at rest and the movement rate otherwise.
  No bone locals change. Path turns take precedence and moving fire keeps its stride.
  Losing the target leaves a stopped soldier facing the last direction until a new
  target or movement. Neither hidden positions nor stale shot targets steer the pose.
  Bikes and independent mounts keep their own pose services. This planar rule does
  not delay fire during a turn or establish the original game's LC-31 firing gates.
- Q6: terrain/water queries retain the explicit unqualified boundary policies in L1.
- Q7: no cover/surface/high-ground combat modifiers, fog, LOS, crush, garrison, abilities,
  reinforcement, victory/retreat or AI were added in the initial slice.
  LC-21 and LC-22 later added material cover at damage delivery. A pending
  hit samples the recipient's current vertex on the delivery tick, including
  after a restore. The land binding retains the effective factors.
  Fog came later (walk rows LC-85 to LC-91): a land content that binds a fog grid
  makes targeting and the shared weapon gates read the published mask; one without keeps every
  object visible, as this slice does (legacy EAWR-5898).

Land checkpoint section 18 is version 7. It retains each living squad's shared target
and scan deadline. Existing child-state records already retain member health/weapons,
live projectiles, projectile identity allocation and delayed damage; their retained
partition buffers also feed canonical hashes. Restore validates surviving identities,
slots and squad bindings against content instead of requiring the original roster size.
Land content domain 3 and adapter-v5 distinguish this active-combat policy. Space does
not emit the land section or use these policies; replay comparisons require equal space bytes.
