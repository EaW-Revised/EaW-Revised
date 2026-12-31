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

### Shots and hills

A unit in range fires at its target even with a hill between them. In the original neither fog nor the weapon's
feasibility test looks at the terrain (LR2-13, LR2-17, debug build), and ours does not either. The shot's flight decides:

- A laser, missile, rocket, grenade or falling bomb ends at the first ground it meets (LR2-01, LR2-05, LR2-07, LR2-11).
- A `DEFAULT` shot passes the ground while it heads for its target (LR2-14): on each axis its step has the sign of the
  way to the aimed hardpoint, else to the target's position plus `Ranged_Target_Z_Adjust`. Once it has missed, or its
  target is gone, the ground stops it. In stock data these are the melee hits, the MZ-8's pulse cannon, Tyber Zann's gun
  and that of the disruptor mercenary.

The original's second exempt state, a shot without a category, is not matched to data: what an absent
`Projectile_Category` becomes there is unread. Here such a shot meets the ground. A step or a way of exactly zero counts
as its own sign, which is our reading.

No rule read so far moves a unit to a clear position. That was not run in the original (LR2-U3).

### Autonomous weapon reach

LC-27/29 and LC-31 through LC-33 use one eligibility check for new and held
targets, before priority or stickiness. Within the leader's effective attack
distance, an armed leader or standalone shooter needs one live automatic
weapon that passes deployment, attack and ability modes, category, range
and arc together. A lone vehicle that stands still after a move is excused from
the yaw arc of its object turret, because it turns to the target (LC-31, below).
An unarmed leader can still select for armed squadmates.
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
and release remain with shot service. These are unverified adapter choices.
Dropping an unsuitable hold
does not advance the next scan (LC-30).
### Land object turrets

An object gun with `TURRET` in effective `LandBehavior` or `Behavior` uses
the shared ordinary turret service (LC-32, UA-05, WWP-17). The land model
supplies the pivot, optional barrel and numbered muzzles. A missing barrel
leaves pitch on the pivot. An unresolved pivot or missing drive speed leaves
the existing body gun usable without a readiness gate. Turret diagnostics
do not remove a building's obstacle geometry.

A shot without an aimed hardpoint goes for one of the target's `Target_Bones`, drawn per shot (WWP-50), at the bone's
bind position. Without such bones it goes for the target's position plus `Ranged_Target_Z_Adjust`, 6 when the type omits it. In stock land data only
the AT-AT and Veers' AT-AT name bones, all three inside the body and head, 72 to 80 above the ground. The AT-AT's height
adjustment of 50 lies between its legs, below the body that begins at 66: until the land loader read the bones, shots at
it passed underneath.

A land type with `POWERED` in `LandBehavior` or `Behavior` enters with a full
`Energy_Capacity` pool ([EN-01](space-damage.md#energy-pool)), and its object
gun draws the projectile's energy cost from it
([EN-05](space-damage.md#energy-pool)). Stock tanks and anti-vehicle turrets
pay 5 to 10 a shot, so without the pool they never fire. The pool refills by
`Energy_Refresh_Rate` on the unit's own recharge frames, after the shot is
paid for (EN-02, EN-03). Stock pools refill whole each time.

A land type with `SHIELDED` recharges its shield by the space rules: it gains
`Shield_Refresh_Rate` every `ShieldRechargeIntervalInSecs` on its own phase
(DG-13), scaled by its live shield generators (DG-14) and its active modes
(AB-22). It pays `EnergyToShieldExchangeRate` per point from its pool (EN-04).
An emptied shield comes back only to `Depleted_Shield_Regen_Cap` until
`Depleted_Shield_Disable_Time` has passed (DG-15), and an ion stun costs it the
turns that fall inside the stun (IS-11). Being hit does not delay a turn. The
debug build's service has no land case of its own. A type that needs base power
and has none keeps its schedule, but its pool is empty (EN-02), so it gains
nothing.

`SHIELD_FLARE` (WLAB-11) spends the whole shield when its charge ends. The
original reads the remaining shield share, empties the shield through the same
setter as damage, then deals the damage. So the flare starts the depletion
effect (DG-08): the shield is held at `Depleted_Shield_Regen_Cap` for
`Depleted_Shield_Disable_Time`, then gains `Shield_Refresh_Rate` again. A flare
during the effect empties the shield but does not restart the effect. A shield
that was already emptied during the charge is set to zero as well: the flare
then deals no damage, and the effect starts again if it had ended. Source:
debug build. What it shows is WLAB-86.

A recording of the original on Naboo (2026-12-25, twelve stock types) agrees:
every gain is the authored `Shield_Refresh_Rate` on one fixed 90-frame schedule,
an emptied shield is held at 0.25 up to 4.9 s and gains in full from 5.4 s, and a
gun that cannot pay for its gain skips that turn. Ion stun was not recorded.

A squad leader with only this gun skips autonomous targets below minimum
range. Standalone buildings with only this gun use the shared immobile reach
test. Ordered attacks keep their requested target. Each gun tracks the live
hostile during recharge, waits for alignment and launches from its rotated
muzzle. A direct checkpoint restores current and desired angles, target,
readiness and return-to-rest timing. The shared yaw and pitch limits default
to 360 and 180 degrees (WSW-45). A grenade gun, such as the SPMA-T's, raises
its barrel to the lob angle and holds fire when no arc reaches the target
(WPJ-43). Deployed limits remain open.

**Limited arcs (LC-31).** A single vehicle ordered onto a target in reach that
none of its turrets can turn to (an AT-AT turns its head 55 degrees either
way, an AT-ST 90) turns its body on the spot until it faces the target, and
fires as soon as the turret bears. A target type with
`Should_Cause_Limited_Turrets_To_Turn` off never causes that. The original
asks on every service. Here a standing squad with an order asks once a second.

A target the vehicle found itself turns it too, while it stands still. The scan
(LC-30) then also takes a target outside the turret's arc, and the body starts
its turn on the next frame. Move, Attack and a completed Barrage allow this
turn, even if the body stayed in place or the ordered target is gone. A vehicle
that came off a transport can turn too. An explicit Stop withdraws that
permission. While walking or without permission it drops such a target.
At equal priority a target the turret
already points at wins from a nearer one it does not (LC-29). A `BARRAGE` keeps
the body on its point; when it expires the body turns back to its target. A
walker's turn ends within ten degrees of the bearing, so it is not always exact.

The original (debug build, Naboo, 2026-12-23 and 2026-12-26, orders from a
script, AI suspended):

| Scene | AT-ST | AT-AT |
|---|---|---|
| Walks past an enemy and stops; enemy behind | Took it 16 to 26 frames after the stop (7 runs), turned on the spot | The same, 17 frames |
| Walks away from an enemy never in its arc, stops | Took it 15 frames after the stop, turned | The same, 30 frames |
| Enemy beyond the attack distance after the stop | No turn, no walk | Not run |
| Never moved since a script created it, enemy behind | Took and dropped it on every scan, no turn | The same, also when that enemy shot it |
| Never moved, ordered to stop, enemy behind | No turn | Not run |
| Never moved, attack order whose target was then removed, new enemy behind | Turned | Not run |
| Landed by a transport, enemy then placed behind | Took it 6 frames later, turned | The same, 3 frames |
| Placed by a script teleport, enemy behind | Turned | Turned |
| One enemy in the arc, a nearer one behind | Kept the one in the arc | Not run |
| `BARRAGE` behind it expires, enemy in front | Turned back 5 to 7 frames later, fired after 30 to 39 | - |

Eight AT-ST turns fit one model: one frame at rest, the opening, then full and
half steps of 7.5 and 3.75 degrees a frame until ten degrees or less remain. A
turn of 152.3 degrees stopped at 142.5, one of 176.7 at 176.2.

Further AT-ST trials on Naboo (debug build, 2026-12-28, AI suspended, fog off)
placed the walker without a teleport. The enemy was a stationary tank.

| First order | New enemy behind the body | With Stop before the new enemy |
|---|---|---|
| Move, 104 units travelled | Turned | Held its bearing |
| Move, destination 12 units away, no travel observed | Turned | Held its bearing |
| Attack, turned in place, first enemy removed | Turned back | Held its bearing |
| Barrage to the rear, no travel | Turned back | Held its bearing |
| Barrage straight ahead, no travel or initial pivot | Turned | Not measured |

With the tank already in front during the rear Barrage, the walker fired at
it 30 frames after expiry. Without a tank and with opportunity fire disabled
it kept the rear bearing. Both trials had zero travel. The simulation records
the order to face the Barrage point separately from an explicit Stop (WLAB-35).

Cancelling the ability before the first shot releases the point without
starting the countdown. In the original on Naboo, cancellation one frame
after a rear mark prevented the pivot. At five or 21 frames the walker
finished turning to the mark. In both cases it could then turn to a new
tank behind it, unless given Stop first. The simulation keeps the facing
order and finishes only a pivot that has started. During a walking
redirect the simulation drops the pending turn on cancellation until
the first pivot clip opens, including the frame when the foot plants.
Cancellation during the coast remains unverified in the original.

**Stop before the first Barrage shot (WLAB-35).** On Naboo (debug build,
2026-12-28, orders from a script), a scout received a mark about 150 units
behind it. There was no other target at Stop.

| Stop after the mark | Hull | Barrage |
|---|---|---|
| 1 frame | Kept its bearing | No shot, still reported as on after 408 frames |
| 5 frames | Opening finished about frame 8, exit about frame 13, bearing unchanged | Dropped the attack target at once, no shot, still reported as on after 408 frames |
| 22 frames | Finished the step and planted after about 141.6 degrees | First shot at frame 31 or 32, normal duration, no turn to a tank placed later |

After Stop at frame 5, the scout briefly picked up a tank introduced behind
it on five sampled scans. The barrel swung about 51 degrees and returned.
The samples do not establish that the tank caused that swing. The simulation
releases the gun to scan again. The hull stays put and the gun drops a
contact outside its arc between scans.

With the mark about 420 units away, Stop at frame 15 halted the approach.
The scout dropped the target and never fired. Barrage still showed as on
about 300 frames later.

The simulation uses the first leg step as the commitment point. This is
inferred from the captures. The opening can go directly to the exit. Once
a step starts, the walker finishes it (142.5 degrees for the opening and
first full step) and the turret can cover the remaining 37.5 degrees.
The player's Stop and a script's `Stop` share the order handler
([TL-21](foc-tactical-ai.md)).

**Open** — whether a walker stopped early fires at an enemy inside its arc,
and what an early Stop does when the mark is already in the arc. The precise
boundary between the rear trials at frames 5 and 22, Stop during a coast,
and Stop after the first shot also remain unverified.

Not matched: an AT-AT that found a target 70 behind it, inside its minimum range
of 90, walked out by itself (70 to 120). Here only an ordered target does that.

**Guns without a turret (LC-31).** A vehicle or hero without the `TURRET`
behaviour aims with its whole body: the MZ-8, the TIE Crawler, the swamp
speeders, the droideka. In the debug build's targeting service such a body,
once it stands, turns to any target it holds in reach. The turn is
`Max_Rate_Of_Turn` a frame, without a path or a leg clip. It needs no order and
no earlier move, and neither Stop nor `Should_Cause_Limited_Turrets_To_Turn`
prevents it. The gun may fire in the frame that leaves at most half a frame's
turn; the body then snaps onto the target. A type whose model has an `ATTACK`
clip does not fire on the move. Any other type does, inside its arc.

The turn reads the published poses and keeps no state, so nothing is saved for
it. Only a gun with authored or default extents takes part. Squads aim through
their team and are not covered.

A swamp speeder has two headings (`UseSecondaryFacing`, WLPA-102). The debug
build turns and tests the body's own heading, at the full `Max_Rate_Of_Turn`,
and the gun's arc lies around that heading. A half turn takes ten frames at the
stock 18 degrees a frame. The visible hull trails and the gun does not wait for
it. Unverified: how fast that hull follows here. It turns at its rate for a turn
on the spot, and finishes the turn when the target is gone.

A lone body whose walk was dropped keeps its heading. It used to go on turning
towards the point its path had reached, away from a new target.

**Delayed shots (WWP-54).** `Projectile_Appearance_Delay_Frames` of a land body
lists one delay per muzzle bone ("2,1" on the AT-AT, 30 on the MZ-8). The shot
is created with the `ATTACK` clip and stays hidden at its muzzle until the
delay ends, so the MZ-8 charges for a second before its bolt flies. The body's
own `SFXEvent_Fire` still plays at once.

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
Attached models and their markers follow the current socket on the drawn
hull. Inline equipment follows the same posed skeleton. A hostile reticle
order names that body and slot. Selection and ordinary hull clicks keep their original root.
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
Deploy holders gate body and mount fire by deployment state (LC-31). A mount may
have the opposite rule of its body weapon: the SPMA-T's small guns fire packed
and its body gun deployed, the Dark Trooper III's launchers fire deployed and its
body gun packed. On a type that never deploys, binding still defers a mount
restricted to one deployment state unless its body weapon has the same restrictions.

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
- Q3: idle units do not chase on their own. An explicit Attack on a target beyond the squad's
  attack distance walks the squad towards it (a lone approach slot at 0.9 of the reach from the target,
  re-read once a second, re-planned when the target has moved by a quarter of the reach); the
  squad stops 10 inside the edge of its reach (below), or earlier in reach when its walk brings it no nearer: at the plain
  attack distance from a target squad, and at the attack distance less 10 from the wall of a building. A squad that already
  reaches the target fires from where it stands. A packed launcher deploys on arrival, by the same
  test as an order in reach: inside its minimum range, or with no gun that may fire at the target, it stays packed.
  LC-29 (debug build): an Attack that sends several squads forward assigns destinations together.
  The approach distance includes the smaller hard half extent of the target, or the soft radius for
  a hardpoint. A squad closer than that distance plus `Solo_Attack_Range` and its own hard radius
  approaches alone. Inside `Short_Range_Attack_Formation_Coefficient` times the approach distance
  a formation recruits only its own type. Other recruitment and slots follow LMF-02 and LMF-06.
  The shortest approach distance gives the outside of the first arc. Each arc takes as many formations
  as fit, allowing the greatest half depth on both sides of their centres. A deeper formation that
  fails to fit still sets the depth consumed before the next arc. Placement starts in the
  middle and works out in lateral order, trying blocked places five degrees farther round.
  The original also maps a single formation left outside reach. It adds `BetweenFormationSpacing`
  to the half extents of both the arriving member and its neighbour. The summed area of the
  neighbours it hits must stay below 15 percent of the original formation area. The target's own
  box is excluded from that sum.
  `Base_Land_Targeting_Arc_Angle_Coefficient` starts at 0.2 in stock data, giving 72 degrees to each
  side. A failed layout subtracts 0.2 and tries again while the coefficient exceeds -1.
  A new group Attack includes squads still moving under the order it replaces. Ours uses the
  direct bearing in place of the arrival segment around bends. Squads without a legal group
  layout keep their individual approaches.
  Early stopping on a shared approach works by rank (debug build). The last rank still walking
  can span several rows. Every member of that rank must be in reach and outside minimum range
  before any of them stops early. A raised non-allied base shield separating any shooter from
  its target also holds the rank on its route (LBS-10). The dome radius is reduced by the
  shooter's hard radius. An ordinary dome counts if any ordinary weapon projectile does shield
  damage. An upgraded dome always counts. Each member then checks its own box for overlap. This lets
  the front row fire while it advances far enough for the rear row to come into reach.
  We use the LMF-06 hero and range ordering and the movement service's overlap check.
  Mixed-type range equivalence and the original crush and infantry exceptions to this stop
  check are not reproduced here.
  On a chase recheck a stationary vehicle outside reach can take a fresh place on the arc.
  The retry starts at the body's actual position even if its path anchor went farther. It uses
  the checked destination directly. Later retries that tick see the chosen box at its new position
  and heading in squad order. The retry keeps a neighbour's active detour under the usual
  path replacement rule (WLPA-105).
  A squad ordered onto a target that is too close walks away from it (LC-31; debug build, the attack path's minimum range
  adjustment and its clipping). Too close is its own `Targeting_Min_Attack_Distance` plus the target's half size. That is the
  front half size. The side one counts only for a squad within 0.7 of exactly side on: the test compares the offset along the
  target's facing itself, not its share of the distance. A building that blocks the ground (`LAND_OBSTACLE`) counts from its
  centre, by the minimum alone, however large it is and whether it stood there at the start or was built during the battle.
  The walk aims at the first open position at least the minimum plus a fifth of the way to the attack distance from the target
  (LP-24), and stops as soon as the target is no longer too close. In the open that is straight back. Around a wall behind it
  the squad takes the path to that position. A packed launcher does the same, and one that deploys on an order (the MPTL
  and the SPMA-T) deploys there.
  The original's goal leaves the half size out, so beside a vehicle whose front half size is more than that fifth a unit could
  reach its goal and still be too close. Ours then aims beyond the larger half size, and its first ring is as much wider. That changes nothing for the stock AT-AT
  as a target: its 49 is less than the fifth of an AT-AT (62), an SPMA-T (56) and an MPTL (60).

  | Original (debug build, Naboo, 2026-12-24 and 25, orders from a script) | From | Too close up to | Stopped at |
  |---|---|---|---|
  | AT-AT onto an AT-AT, exactly side on | 80 | 90 + 17.5 = 107.5 | 107.5 |
  | SPMA-T, the same | 120 | 220 + 17.5 = 237.5 | 237.5 |
  | MPTL, the same | 100 | 200 + 17.5 = 217.5 | 220.6 |
  | SPMA-T onto a Juggernaut (no facing set) | 150 | 220 + 30 = 250 | 250.4, deployed |
  | MPTL, the same | 150 | 200 + 30 = 230 | 232.6, deployed |
  | SPMA-T, an Empire barracks 110 behind it, the AT-AT's facing read | 120 | 220 + 49 = 269 | 270.3 |
  | MPTL, the same | 100 | 200 + 49 = 249 | 251.6 |
  | AT-AT, the same | 80 | 90 + 49 = 139 | 164.4 |
  | MPTL onto a Rebel heavy vehicle factory | 250 | 200 | stayed and fired |
  | MPTL, the same | 138 | 200 | 202.1, fired |

  Four more walks past a barracks (SPMA-T 269.1 and 270.6, MPTL 251.8 and 250.7) fit the front half size as well. In the open
  the units walked straight back, whichever way they faced; past the barracks they went around its near side, and the AT-AT
  around its target. Unexplained: why that AT-AT went on for another 25; by the rule ours stops at 139.
  The original takes the largest minimum in a group order. Ours decides per squad.
  A lone crusher ordered onto a target it can crush drives onto the target's position instead, by the same too-close test
  (debug build). LC-23..25 use the model's separate CRUSHER boxes and the enemy's world bounds.
  While moving to a destination, a SQUASH body delivers one hit per overlapping victim per service. The hit uses
  1,000,000 damage and Squash_Damage_Type (default Damage_Crush in the debug build). Either of the first two
  active mode flags can veto a normal crusher. Supercrushers bypass that veto and also admit supercrusher-only
  victims. Both Cache_Crusher_Boxes paths currently use the bind pose. Moving subobjects on uncached models
  (the stock AT-AT authors `Cache_Crusher_Boxes` No) and exact contact timing remain unverified.
  Capture of the original (debug build, Naboo, 2026-12-25, orders from a script, AI suspended). An AT-AT ordered onto a
  Rebel trooper 60 away drove at it, killed it 5 to 8 s after the order and finished the walk where it had stood. A
  trooper made invulnerable moved about 33 to the side while the AT-AT set off; the AT-AT followed and stopped on it. A
  stormtrooper 45 away died the same way. Ordered onto an AT-ST 60 away, which only a supercrusher can squash, the AT-AT
  first drove 33 towards it, the AT-ST died, and the walk ended 117 to the side of its first position. That reads as a
  drive at a victim that moved off; the AT-ST's own path was not recorded, so this is unverified. In an earlier capture
  (2026-12-23) of the same order the AT-AT walked over the AT-ST and stayed there.
  An AT-ST, which has no minimum range, stood and shot a trooper 40 away. Infantry of a
  faction with `Scatters_From_Crushers` gets out of the way of a crusher (LC-110..112).
  A target fogged for the owner is not walked to (LC-90); a walk already under way is finished.
  The original (debug build, Naboo, 2026-12-22, attack orders from a script) stops at the attack distance too and holds
  there: stormtroopers (140) at 142 from the target, a T2-B (200) at 206, an AT-ST (240) at 229, an AT-AT (400) at 379.
  A packed launcher deploys once it stands still with a player's attack order on a target it sees (debug build, the
  targeting service). A script's order does not count as one: an MPTL (500) ordered by script from 400 and from 700
  drove into the target without deploying. Unverified: where a launcher ordered by a click from beyond its
  range stops, the slot fraction and the re-plan cadence. A deployed launcher packs up for an attack order beyond its
  reach, and stays when its target leaves (WLAB-90).
  Reach is one answer for the whole squad, as in the original (debug build, the targeting reach test and the weapon
  service; its melee attackers, which measure to the nearest member, are not modelled). It runs from the attacking
  squad's own position, or a lone vehicle's body. To a target squad that moves in formation it ends at that squad's own
  position, the attack distance plus 10. To any other target it ends at the target's position plus the hard extent facing
  the attacker, or at the hardpoint aimed at plus the target's soft radius. The order, the walk, the launcher's deploy
  test and the soldiers' object weapons all read that answer: a soldier fires wherever it stands in its squad, so the rear
  rows fire too, and so do the survivors of a squad whose front row died on the way in. The shot itself still runs out: it
  flies the attack distance plus the soft radii of the target soldier and of its squad's ideal box, so a soldier far to the
  rear can fire short. Hardpoint weapons keep their own range test (their range plus the target soldier's soft radius), as
  in the original. That is why a walk goes on past the outer edge of the reach: a unit whose hardpoint guns reach no
  farther than its attack distance would stand there without firing. The original ends its walk inside the edge too: it
  shortens the path from its end in steps of 10 for as long as the reach test passes. That gave 4 to 31 units inside the
  edge in the four cases above; a walk at a building is read, not measured. Such a unit that already stands within the last
  10 of its reach when it gets the order neither moves nor fires; by its rules the original does the same (read, not
  measured). A flying craft is measured at its body on both sides.
  A body gun that throws grenades does not use its attack distance at all (debug build, the targeting reach test): it reaches
  a target when an arc at its projectile's speed runs from the attacker's own position, not from its muzzle, to the point
  aimed at plus `Ranged_Target_Z_Adjust` (WPJ-43). The turret and the shot then need an arc from the muzzle as well. The
  same rule holds for all twelve mortar placements recorded on Naboo (2026-12-23): at a Juggernaut up the slope the Hutt
  mortar fires at 130 and is silent at 140, the Empire mortar fires at 170 and is silent at 180; on level ground it fires at
  200 and is silent at 215. Their authored 400 and 500 play no part. The arc can be shorter than the authored distance, so a
  walk towards a target is planned to where an arc reaches it, in cuts of a tenth of the distance (ours). The walk goes on
  until the first frame in which the arc reaches, and then a squad brakes at its slowest member's rate: over 11 for
  mercenaries, at 1.55 per frame. Two captures of the original (debug build, Naboo, 2026-12-24, attack orders from a
  script) gave that rule: ten mercenary walks on level ground stopped at 133.8 to 135.9, where the arc reaches 145.5 to
  147.1; walks up the slope stopped at 86, 105, 116 and 128, each about 11 past the point where the arc
  first reached. An SPMA-T stood at once, within about a unit of its arc's edge (478.5 of 479.5, and four more).
  **Missing: base shields (legacy EAWR-11892).** The original does not count a target as in reach while an enemy base shield lies
  between. That is why a squad ordered from 600 walked on to 81: Naboo's small generator at (4284, 2853) has a radius of
  370, and the squad stopped 2 behind its edge. Land battles here have no base shields.
  A strafing craft is left out: it flies at its target from any distance itself and its squad's anchor stays put
  (LR6-18, [land-content-adapter](land-content-adapter.md)).
- Q4: death frees movement/contact and occupancy state immediately. Surviving slots
  retain their offsets. Empty squad roots, requests and pending searches are removed.
  Corpse/death-clone selection and persistence belong to the presentation follow-up.
- Q5, land bolt launch (WWP-47, [WDP-09](space-weapon-fire.md)). The simulation
  uses the selected animated muzzle before the shot restarts the attack clip.
  In a stock walker trace all 65 Barrage bolts matched the preceding sample of
  their selected barrel within 0.001 world units. On the firing frame that barrel
  had already moved a median 1.777 units.
  The viewer can see a new projectile while the previous skeleton is still posed.
  It holds that marker through the restart, then interpolates to the first simulated
  flight step. A missed sample or unresolved marker keeps the simulated origin.
  Contained shooters retain LC-103's host origin.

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
- Q7: no cover/surface/high-ground combat modifiers, fog, LOS, garrison, abilities,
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
