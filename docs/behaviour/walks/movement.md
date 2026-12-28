# Walk: ship movement, per frame

## Applicability

- Product: Star Wars Empire at War: Forces of Corruption, tactical space. The subsystem walk of
  2026-09-30 (walk 4 of the coordinator's list): every rule the FoC debug build applies each
  frame to move a ship (any unit with a space layer: corvette, frigate, capital, super capital),
  in evaluation order, with the gaps against the remake. It also settles the formation questions
  the squadrons walk left open ([squadrons](squadrons.md) U-02, U-04, squadron escort formation moves (legacy EAWR-692)).
- Sources: **debug build** (the FoC debug executable with symbols, read under the clean-room
  rule; evidence IDs EMV-nn are opaque and their map stays private), **recording** (the fidelity
  traces), **data** (the FoC XML), **unverified**. Most of this subsystem was read before, rule by
  rule, in [space movement](../space-movement.md) (MV, BK, AV, FM, PC, LZ), [space
  orders](../space-orders.md) (OR) and [space weapon fire](../space-weapon-fire.md) (A-04, A-06);
  this walk re-reads their per-frame order and cites them instead of repeating them.
- Out of scope, recorded as an interface: the path finder's search internals (AV-10 to AV-18, as
  documented), weapon arcs and ranges (walk 3, [weapons](weapons.md)), the craft's locomotor
  ([squadrons](squadrons.md)), hyperspace, land movement.

## Scope

- **Objects.** A ship carries the space locomotor (path following, turning in place, the bank),
  a movement formation while it has an order (one per ship in space, FM-01), and the movement
  coordinator that made the formation (one per order). The tracking system keeps every tracked
  ship's prediction per layer (AV-01 to AV-03).
- **Cadence.** The locomotor is serviced every frame; the formation every frame through its
  coordinator; the coordinator's per-layer checks every `MovementReevaluationFrameCount` frames
  (OR-06, 10 in the data). Path searches run in the frame that services the formation (PC-02).
- **Entry points in the frame, in words.** The movement coordinator system services each
  coordinator, which services its formations by layer (the reevaluation of OR-06 and OR-U2) and
  each formation's state (WMV-10 to WMV-19); each ship's locomotor then follows its current path
  (WMV-01 to WMV-06); the ship's targeting may turn it toward its target (WMV-20, WMV-21).
  **Unverified**: the exact interleaving of the coordinator system and the objects' services in
  one frame was not read (the remake's order is MV-02's).

## Rules, in evaluation order

### The ship's locomotor (every frame)

- **WMV-01** (debug build, EMV-01) The locomotor's state is none, moving or stopped; a service
  runs states until one finishes the frame: none becomes moving; moving follows the path
  (WMV-02); stopped levels the bank (BK-04) and sets the speed to 0.
- **WMV-02** (debug build, EMV-01, EMV-02; MV-30 to MV-32) *Moving*: without a path the ship
  stops. Otherwise it simulates one frame along its path (the Hermite curve of MV-30, or the turn
  in place of MV-20) and takes the new position, facing (with the bank, BK-02 and BK-03) and speed.
  A frame that changes neither its position nor its facing stops it; at the path's end the path is
  dropped and the ship stops (MV-32).
- **WMV-03** (debug build, EMV-03; MV-20, MV-21) *Turning in place* is a two-node path at the
  ship's position: from its current heading to the wanted planar heading, lasting |yaw change| /
  `Max_Rate_Of_Turn` times the layer's turn-in-place slowdown (corvette 2, frigate 3, capital and
  super capital 4).
- **WMV-04** (debug build, EMV-04) **No runtime collision in space.** A ship's frame applies no
  collision correction: nothing pushes two ships apart or slows one for another. The land
  locomotors have such a system; the space locomotor never calls it. Ships keep apart only
  through their planned paths: every plan avoids the predictions of the ships of its own layer and
  of static objects (AV-01, AV-13, AV-15). Consequences:
  - ships of **different layers never avoid each other** and can fly through each other: a
    Nebulon-B (frigate layer) crossing an MC80's (capital layer) path passes through its hull, as
    in FoC (AV-01; recording S-14 shows a corvette ignoring a Nebulon-B);
  - ships of one layer avoid each other only as far as their predictions hold: a ship that plans
    first ignores the ships that plan after it, and a stop, a new order or a re-plan of one ship
    can put it in the way of a path planned earlier. Nothing corrects that until the next plan.
- **WMV-05** (debug build, EMV-01; BP-45) The engines' glow brightness is 0.2 + 0.8 x speed /
  `Max_Speed` (clamped 0..1) while the engines are online, flickering while they come back online
  (presentation). The engine sound switches from its idle loop to its moving loop once the speed
  reaches 1.1 times `SpaceIdleMovementSpeed` (audio; the FoC data sets that constant to 0.0).
- **WMV-06** (LZ-01 to LZ-04, the per-unit flight heights worker's read) Heights: a ship is created at its placed
  height plus its type's `Layer_Z_Adjust`, and nothing in space changes its height afterwards
  (MV-11). Move targets and follow points are taken at the mover's own height.

### The formation (every frame, while the ship has an order)

- **WMV-10** (debug build, EMV-05) Each frame the formation first updates the last observed
  position of each destination's target unit, then runs its states until one finishes the frame:
  - *none*: maps and plans the formation (FM-01 to FM-12, OR-05 for a unit destination); on
    success it becomes *moving*;
  - *moving*: WMV-11; *done*: WMV-13;
  - an attack-move's tether (WMV-16) advances.
- **WMV-11** (debug build, EMV-06, EMV-09) *Moving*: the formation keeps its members' formation
  speed and sideways offset (WMV-12), releases members whose staggered planning frame has come
  (FM-08, FM-10), and ends when every member has finished its path: a single destination sends
  "movement finished" and goes *done*; a stacked destination (a diversion over a base order)
  goes *done* when the diversion is an attack on a unit or may not be cancelled autonomously,
  else it cancels the diversion and resumes the base order.
- **WMV-12** (debug build, EMV-09) *Formation keeping* for formations of several members (land,
  and a squadron escorting a unit): a member's sideways error from its slot beyond
  `FormationMinimumSideError` sets a sideways offset coefficient (the error over
  `FormationMaximumSideError`); its forward deviance from its neighbours (counted when it exceeds
  20 units in space) blends its speed between the formation's maximum speed and a slow speed (by
  the deviance over the formation's largest deviance, at least 12 units), and a member ahead is
  never asked for more than the maximum plus sqrt(2 x deceleration x |deviance|). **An escort's slow speed** is the least
  of the formation's minimum speed, half the escorted unit's actual maximum speed and, when the
  escorted unit is itself moving under an order, half that order's override speed; its forward
  deviance compares it with the escorted unit (squadrons U-04, squadron escort formation moves (legacy EAWR-692)). In space a ship's formation
  has one member (FM-01), so a ship's speed comes from FM-09's planning speed alone.
- **WMV-13** (debug build, EMV-07) *Done*, for an order on a unit (attack, guard) the ship can no
  longer see (the unit is fogged, or stealthed and the ship cannot target stealth): the order's
  point becomes the target's last observed position plus the ship's own place from the target, the
  offset its last mapping gave it (its attack slot, or where it stood when it was already in range;
  zero for a unit without a space layer). When that point lies less than 40 units (in the plane, strictly) from
  the ship, the order becomes a move to where the ship stands and the ship drops its attack target;
  otherwise the formation re-plans toward the point. So a ship that loses sight of its target flies
  to its attack slot around where it last saw it and gives up there, and one already in its slot
  gives up at once. The first update after a mapping records the target's position without a fog
  test, so an order on an unseen target starts from where the target is. (This settles space-orders
  OR-U3.)
- **WMV-14** (debug build, EMV-07; U-04 of space-movement) *Done*, otherwise: with FoC's
  `ShouldUseSpaceIdleMovement` (code default **false**; the FoC data also authors false) a
  lone ship with a layer and no target takes an idle drift of `IdleMovementFrames` (code default
  **5**; the FoC data authors 30) plus a synchronized random of up to half that. A position base is replaced by the
  advanced idle destination; an object base retains an idle override. Otherwise WMV-15.
- **WMV-15** (debug build, EMV-08) *The done check*, once a second (every trunc(30 + 0.5)
  frames): when not every member is in range of the destination, a formation that may re-plan
  resets its speed override and plans again; one that may not cancels its diversion (the
  squadrons' only leash: it applies only to a diversion stacked over a base order, and a starting
  squadron's own place is one, WMV-18). The same clock checks a diversion on its way and one whose
  path has ended. A squadron that takes a target by itself gets a formation of its own, whose first
  check comes 31 to 60 frames later (FC-44); on an attack-move under way it diverts with its
  formation, whose clock runs on. Retail (bench runs of 12-13: a standing Acclamator's TIEs against a
  Nebulon-B 955 and 1100 units away) shows it: of 19 diversions 18 had their first check 32 to 62
  frames later, whatever the old clock said, and one joined another formation at once (space-fighters
  FT-09).
  - *On its way* the check does nothing while the squadron and its target share a combat cell, while
    a lone craft's target squadron attacks it, and until the target has moved more than half the
    weapon reach from where the path was planned to (a stopped craft out of reach is checked at
    once). Then a target the squadron may still divert for (WMV-17) gets a new path; any other is
    given up, in weapon reach or not.
  - *With the path ended* a target out of weapon reach gets a new path if the squadron may still
    divert for it and is given up if not. One in reach is kept. A team that has completed a
    destination before counts as in reach whatever the distance; a lone craft is measured (not inside
    its minimum distance, in reach now and one second ahead).
  - Over a unit (an escort or a guard of a unit) the target is given up as soon as the squadron may
    not divert for it, in reach or sharing a cell too. A target in the fog is always given up.
  - After that the squadron goes back to the destination under the diversion: the point it held, the
    unit it escorts, the rest of its attack-move. A target that dies, changes sides or is lost from
    sight takes the same way back; one that was the order itself (an attack order) does not
    (space-fighters FD-09).
  - The way back is planned at once when every craft still has a target and the squadron has no path
    left, which is so when it is called back out of a fight. Otherwise the formation first waits for
    the latest of its craft's next target scans, at least two frames, and for the old path to end
    (space-fighters FT-08).

  So both retail observations hold: the S-99 team, whose fight had begun, chased for 4150 units, and
  a lone craft without a chase range (Underworld's IG-2000 at Kessel) returns to its post once its
  target is out of reach.
- **WMV-16** (debug build, EMV-05, EMV-10; FO-05) *The attack-move tether*: an attack-move keeps a
  tether point from the moment it diverts; the point advances along the move's path at the
  formation's maximum speed. A further diversion is measured from the point, not from the unit. The
  point goes with the diversion, so the resumed attack-move takes any target its next scan finds, the
  one it just gave up included. Called back on its approach, its craft still hold that target and it is
  taken again in the next frame.
- **WMV-17** (debug build, EMV-10; OR-11, OR-13) *May a unit divert for a target?* Never for a
  ship with a space layer (unless its type sets `Disregard_Space_Layer_For_Guard_Attack_Move`,
  which no FoC type does), for a scripted diversion, a movement-locked unit or a target that is
  already a destination. Otherwise (craft) the allowance is `Guard_Chase_Range` on an escort,
  `Attack_Move_Response_Range` on an attack-move, else `Idle_Chase_Range`, plus
  `Autonomous_Move_Extension_Vs_Attacker` when the target threatens the escorted unit or the
  unit itself (a team: any of its members, space-fighters FT-08); an escort of a unit that is moving (not drifting) ignores targets that do not
  threaten it. Moving means that the unit follows a path, which a turn in place is too. The distance is measured in the plane from the destination's current position plus
  the unit's formation offset (not checked once the formation is done), or from the tether point
  on an attack-move; a target beyond the allowance must be attackable from the point on the
  allowance circle toward it.
- **WMV-18** (debug build, EMV-11; squadrons U-02) The scan range a unit's targeting uses is its
  `Targeting_Max_Attack_Distance` plus WMV-17's allowance **only while the unit has a formation**.
  Team creation registers a position destination at the team's current position, so a starting
  squadron can have a completed formation before receiving a player order. Completion preserves
  that formation while it has members and a valid base destination. A squadron that actually
  lacks a formation scans its attack distance only; a present formation contributes the allowance
  when WMV-17 admits diversion. Splitting a completed formation for one team copies completion
  history and resets a position base destination to that team's current position.
  Losing the coordinator's object base destination converts it to a position and
  clears its target attachment, preserving the populated formation and completion
  history. The fallback is the formation path's final node, or its centre position
  when the path has no nodes. Normal target loss and later diversion can therefore
  accept another attack destination. The squadron model uses its retained accepted
  route for that lost base, or the current team centre otherwise; retention of a separate
  base path beyond the fighter combat boundary remains an unmodelled seam.
  A mobile launch creates an ordinary escort destination. In the debug build, the
  moving formation enters done when its team and live members admit movement and no active team path
  remains; done service records completion history when the sole base destination
  remains. Team service copies the leader's movement state and clears its path only
  after every live member's path is gone. Physical idle velocity is not an unfinished path.
  The model approximates movement-start eligibility with the squadron's shared
  movement/approach state and live member path trackers; it has no per-member
  locomotor admission state. It stages sole-base completion after ordinary flight
  in the partitioned squadron service and commits the existing fields in order.
  An active approach or member path prevents completion; an override cannot create
  base history. This applies to ordinary position/attack bases and every escort,
  including player guard-of-unit and attack-move-of-unit orders, not just launches.
  **Named escort-path seam:** FM-24's arrived idle-cell hold stands in for the
  escort's base path. A remote launch remains incomplete until that arrival. If its
  unit is lost first, the existing idle transition keeps the last hold point;
  completion still waits for reaching that point and successfully claiming a cell.
  Ending combat while that hold is pending preserves it and cannot claim the
  team's current position instead. The existing escorted identity retains this
  provenance until completion or a replacement order. Ordinary attack orders
  still hold where combat ends under FD-09. Newly claimed holds use the existing ordered
  FM-24 allocation and FM-26 publication; on the claim tick, the team container
  snaps to the claimed cell point while its members retain their ordinary flight.
  Full escort path copying, per-member admission and the completed-destination reset
  remain unmodelled. Conversion preserves history; a subsequent arrived sole-base
  done service can establish it, admitting later idle diversion and retaliation.
  Until that service completes,
  the existing diversion/retaliation refusal and out-of-reach member-target clearing
  still apply. This producer is sourced from a debug-build reading; no fresh-launch
  retail runtime capture was made.
- **WMV-19** (debug build, EMV-13; WSQ-12) A formation's override maximum speed is set when the
  coordinator maps its layers (FM-09's planning speed) and when it finds an updated path, and
  reset (none) when it re-plans (WMV-15).

### Turning toward a target (the ship's targeting, every frame)

- **WMV-20** (debug build, EMV-12; A-04, A-06) A single ship holding on a unit destination
  that is not moving turns in place (WMV-03) toward the destination's centre plus its firepower
  angle (A-06: 0, +90 or -90 degrees, whichever side carries the most weapon power), when that
  heading differs from its yaw by 10 degrees or more (verified, debug build: FoC's test is greater-than-or-equal,
  unlike the strict test of the combat turn in A-04). This destination turn applies to a unit
  attack-move or guard independently of the scanned combat target, direct targeting and attack
  range. A position destination does not supply this turn. The ship's targeting has a separate
  turn toward its combat aim point (A-04 documents that path and its conditions).
- **WMV-21** (debug build, EMV-14) Turning toward a squadron target faces the squadron's best
  craft for this ship (the targeting's team-member choice), not the squadron's container.

### Orders and the coordinator (every reevaluation interval)

- **WMV-30** (OR-02 to OR-17, FM-01 to FM-12, PC-01 to PC-08) The coordinator's mapping, the
  approach slots, the group move, the per-layer stagger and the re-evaluation stand as
  documented; OR-U1 and OR-U2 (FoC maps and checks a coordinator's ships by layer together) stay
  the remake's project choices OP-02.
- **WMV-31** (debug build, E662-01; stable capital-ship attack approach (legacy EAWR-662), planned attack-approach paths) The approach check reads the end of the ship's
  submitted path (its prediction past its end), not a re-plan.
- **WMV-32** (not re-read) the group-move formation fallback (legacy EAWR-613) (sliced-search and group-clipping correction, PC-09) is that ticket's; this walk
  found nothing in the formation's per-frame service that contradicts it.

## The existing rules against this walk

| Existing rules | Verdict |
| --- | --- |
| MV-01 to MV-33 | same (WMV-01 to WMV-03) |
| BK-01 to BK-05 | same (WMV-01, WMV-02) |
| AV-01 to AV-20 | same; **missing there**: the statement that nothing else keeps ships apart (WMV-04) |
| FM-01 to FM-12 | same (WMV-10, WMV-11) |
| PC-01 to PC-08 | same (project choices stand) |
| LZ-01 to LZ-04 | same (WMV-06; authored ship flight heights) |
| OR-01 to OR-17 | same; **OR-U3 settled** by WMV-13 |
| A-04, A-06 | same (WMV-20) |
| U-04 (idle drift) | still unverified (WMV-14) |
| space-fighters FO-05 | **differs**: the tether is a point advancing along the path, not the leader (WMV-16) |
| space-fighters FM-21 | **differs**: the escort's speed (WMV-12), squadron escort formation moves (legacy EAWR-692) |
| squadrons U-02, U-04 | settled (WMV-18, WMV-12) |

## Gaps against the remake

Our code: `src/sim/tactical/motion.cpp` (the locomotor and the search), `session_step.cpp` (orders, groups, squadrons),
`session_tracking.cpp` (approaches), `combat.cpp` (A-04, A-06).

| Rules | Ours | Verdict |
| --- | --- | --- |
| WMV-01 to WMV-03 | `sample_motion`, the motion phase | same |
| WMV-04 | no runtime collision; plans avoid same-layer predictions | same: the owner's Nebulon-B through an MC80 is FoC's behaviour |
| WMV-05 | BP-45 glow; engine loops not played (battle-audio) | same for the glow; audio out of scope here |
| WMV-06 | LZ rules, authored ship flight heights | same once authored ship flight heights merges |
| WMV-10, WMV-11, WMV-19 | FM and OR rules | same |
| WMV-12 | none for squadron escorts (FM-21: the carrier's exact position at `Max_Speed`) | **differs**, filed as squadron escort formation moves (legacy EAWR-692) |
| WMV-13 | OR-08: the unit flies to its own place from its lost target's last observed position and drops the target less than 40 units from it, exactly 40 not included (`session_step_targets.cpp`). Project choices: the move there is planned at the order's next check (OR-06), and the offset is measured from the target's centre. A squadron's attack order: FO-03 ([space-fighters](../space-fighters.md)), with a zero offset and the test on its idle cell's point | same |
| WMV-14 | none | same for FoC's disabled default; enabled idle drift is not implemented |
| WMV-15, WMV-16, WMV-17 | squadrons: the once-a-second check gives up a target the squadron may not divert for, and the squadron returns (space-fighters FT-08); scans and retaliation use the same range, with the extension from the remembered damage (WTA-30) | same, but: an attack-move on its way admits any target its craft find (FO-05), as the original does until it has diverted |
| **WMV-18** | optional formation presence, base destination and completion history; member scans add allowance only when diversion is admitted | same for creation/presence and completed position bases; full destination stacks and attack-move tethers remain incomplete |
| WMV-20, WMV-21 | `session_world.cpp` destination snapshot; `combat_aim.cpp` A-04/A-06 | destination centre and combat aim are separate; the team-member choice follows FO-04 |
| WMV-30, WMV-31 | OR rules, planned attack-approach paths | same once planned attack-approach paths merges |

### Per-kind motion tag consumers

The debug-build tag-table and accessor cross-reference review distinguishes a parsed value
from a flight consumer (motion tag coverage (legacy EAWR-843)). Evidence E843-01 is the parser
table review, E843-02 the accessor cross-references, and E843-03 the branch review; the raw
receipts remain private. The kinds below mean the ordinary layered ship flight and craft
flight described by WMV-01..WMV-03 and FM-01..FM-08.

- **WMV-40** (debug build, E843-01..E843-03) Ship path flight does not consume `Max_Thrust`
  or `Max_Lift`. Craft flight uses thrust for its speed step and lift for its pitch step.
  An alternate locomotor's thrust/lift reads do not establish a consumer in ordinary ship
  path flight. Separately, attack positioning reads `Max_Thrust` when `Keep_Moving_In_Battle`
  is enabled, to derive a stopping-distance threshold from maximum speed squared divided by
  twice thrust. That flag defaults to false and is not authored in the effective FoC XML;
  this optional AI consumer is distinct from ship acceleration.
- **WMV-41** (debug build, E843-02, E843-03) The movement coordinator fetches `Min_Speed`
  before assigning the object to a layer. Its minimum-speed ratios affect merging objects
  with no layer; the layered ship branch does not use the fetched value. A ship's path
  speed has no `Min_Speed` floor. Craft flight and formation speed use the minimum speed
  as documented by FM-01 and WMV-12.
- **WMV-42** (debug build, E843-01..E843-03) Ordinary ship acceleration and deceleration
  use `OverrideAcceleration` and `OverrideDeceleration`, falling back to maximum speed
  when the corresponding override is zero. Craft flight changes speed by `Max_Thrust`,
  not either override. Generic formation upkeep has a separate read of each formation
  member type's `OverrideDeceleration` for speed limits based on forward and sideways
  error; a craft flight exclusion does not establish absence of that formation consumer.
  The type default is zero (E2675-01, debug-build type initialization), and the formation
  read does not replace zero with maximum speed. For a member behind its row, its forward
  speed is capped at formation maximum speed plus `sqrt(2 * deceleration * abs(deviance))`.
  The sideways ceiling is the smaller of member maximum speed and formation maximum
  speed plus `sqrt(2 * deceleration * abs(shift * maximum-side-error))`. Upkeep normalizes
  `(1, shift)`, divides the forward speed by its forward component, and, only when the
  signed sideways component is positive, caps the result by the sideways ceiling divided
  by that component; finally it clamps to `[0, member maximum speed]`. Thus an absent or
  zero override bounds positive correction at formation speed. Ordinary layered ships
  use their separate slot/path locomotor, not this no-layer formation upkeep.
- **WMV-43** (debug build, E843-01, E843-02; WSQ-33, DG-26) `Minimum_Follow_Distance`
  is read by craft following, and `Out_Of_Combat_Defense_Adjustment` by craft moving,
  idle and stopped flight. Ordinary ship flight reads neither value. The defense
  adjustment is a damage modifier maintained by craft flight, not a ship speed value.
- **WMV-44** (debug build, E843-03; data) Formation upkeep's deceleration read is on the
  formation member type, not necessarily on each child craft. Stock standalone
  `Millennium_Falcon` has the craft locomotor, no space layer and `OverrideDeceleration`
  0.3. The no-layer coordinator can include it in a group formation, whose upkeep reads
  this authored value to bound speed when forward or sideways slot error is present.
  Squadron containers supply their resolved `Create_Team_Type` data, rather than the
  purchase template, to this formation routine;
  a deceleration authored only on their child craft does not prove that route consumes it.
  The type getter scales the override by actual maximum speed over authored maximum
  speed only when the type maximum is nonzero; with an explicitly zero maximum it returns
  the raw authored override directly, without `Object_Max_Speed_Multiplier_Space` or live
  speed modifiers: E2675-01's debug-build getter returns the stored override in its zero
  branch, discarding the computed actual speed; the multiplier enters through the actual
  speed ratio in the nonzero branch. It never substitutes a child's maximum or deceleration. An omitted
  `Max_Speed` retains the nonzero type default (0.25, E2675-01), so it still uses the ratio.
  Actual base speed is the smaller of the member type maximum and its live team
  roster minimum; speed modifiers belong to the formation member itself. The remake
  gathers that minimum in its existing roster pass and uses its existing movement
  ability, upgrade and disabled-engine inputs.
  This is static debug-build reachability, not a retail measurement of the resulting trace.
  The remake applies this through the squadron profile of the member, including standalone
  craft profiles. Craft flight still changes speed with `Max_Thrust`. The stock Falcon
  group contract traces slot error before and after binding correction limits; original-game
  group settling remains unverified against retail.

- **WMV-45** (debug build, E7647-01..03) `Mass` is a velocity retention factor
  in a separate inertial flight controller: after thrust, speed limiting and lateral
  braking, the controller multiplies its velocity by the authored mass. Its debug
  assertions require a value between zero and one. `Begin_Turn_Towards_Distance`
  belongs to that controller's steering toward a point. Neither getter has an
  ordinary layered-path or craft-flight caller. Adding either value to MV-01's
  path acceleration would therefore change the wrong controller. The alternate
  controller, including its throttle, brake and steering state, is not implemented;
  its coverage stays open rather than claiming that the original ignores the tags.
- **WMV-46** (debug build, E7647-01..03) `Stopped_Rate_Of_Turn` supplies the
  walking controller's stationary turn rate and walking/jetpack turn animation
  playback. A nonpositive value falls back to `Max_Rate_Of_Turn`; the animation
  multiplier is the resulting positive rate divided by positive
  `Rotation_Animation_Speed`, or one otherwise. The getter and animation-multiplier
  cross-references contain no ordinary ship or craft flight consumer. Authoring
  the tag on a space class does not replace WMV-03's turn rate.
- **WMV-47** (debug build, E7647-01/02) `Min_Speed_Fraction_For_Turn` is read
  only by the path corner annotation described in WLPA-90. That routine returns
  before reading movement values unless the active mode is land. The tag has no
  ordinary space-flight consumer; the remaining land corner merge/shift and
  unadapted land-object gaps stay open.

- **WMV-48** (debug build, E7647-01..04; corrected by a later debug-build read and a
  retail capture, E10528-01) A formation has two minimum speeds. **Pacing** (the upkeep's row
  correction) takes the largest `Min_Speed` of its members' original types. For a squadron
  team that is the squadron type it was made from, not its `Create_Team_Type` container, and
  when the data loads a squadron type's `Min_Speed` becomes the largest of its craft types'
  (its `Max_Speed` the smallest of theirs), whatever it authored. So a squadron never paces
  below its craft's minimum. The space speed multiplier scales it once and disabled engines
  scale it again; ability and upgrade speed multipliers do not enter. **Grouping** (WMV-49's
  merge test) reads the minimum of the member's current type, the `Create_Team_Type`
  container, without an object; a container that authors none has 0. A standalone craft is
  its own formation member and uses its own type for both. The capture: a Remake HMP gunship
  squadron (`Max_Speed` 2.5) and a Vulture droid squadron (3.5), craft `Min_Speed` 1,
  containers without one, moved with one order: the squadron 1000 units ahead slowed to
  about speed 1 and never stopped, and the one steering back onto its lane flew that floor
  times the steer's factor. Ordinary layered ship paths retain WMV-41's absence of a speed
  floor. Remaining seams: formation maximum speed and neighbour selection keep FO-11's stated
  approximations; escort-specific half-speed caps remain WMV-12's separate consumer.

- **WMV-49** (debug build, E7647-05..07) No-layer formation merge compatibility
  calls `Max_Speed` on each formation member's type without a live object. In
  that call the getter returns the raw authored type maximum, default 0.25:
  it does not apply the space multiplier, roster limits, ability/upgrade changes
  or engine disable. A squadron uses its resolved `Create_Team_Type` container,
  independently of its children's maximum. WMV-48's minimum getter still applies
  space scaling in the same comparison. The existing merge predicate compares
  each minimum against 0.9 of the other's maximum and refuses a nonpositive
  maximum. The remake now binds the raw maximum as a separate merge input and
  includes authored container maximum in content identity even without an
  authored deceleration override. Direct simulation callers may omit a bound
  container maximum and retain their supplied craft maximum.
  **Separate live-speed gap:** a maximum read with a live team first limits the
  type maximum by the smallest surviving member's base maximum, then applies
  that object's live speed modifiers. Formation maximum reads the locomotor's
  live speed; ordinary group flight still uses FO-11's documented approximation.
  Fixing merge admission does not close live movement or escort speed caps.
- **WMV-50** (debug build, E7647-08) `Space_Full_Stop_Command` admits a
  separate selected-unit flying action in space. Its base locomotor action
  does nothing; the alternate inertial controller's action enters its flying
  stopping state. It is distinct from the ordinary coordinated Stop order
  documented by EAB-14. The remake has no alternate inertial stopping controller,
  so this tag stays an implementation gap alongside that controller's other inputs rather than changing
  ordinary Stop admission or claiming that every space ship consumes it.

- **WMV-51** (debug build, E7647-09) `SpaceLocomotorFacingLookaheadAcc`
  advances the facing lookahead toward the type's `MaxFacingLookAheadFrames`
  limit during bomber flight over land. The getter's only consumers are in that
  land flight controller; its name does not establish ordinary space ship or craft
  flight support. Land bomber coverage remains separate.
- **WMV-52** (debug build, E7647-09) `Movement_Directions_Count` selects
  facing and travel direction for the walking controller. Counts above one choose
  among evenly spaced directions, one keeps the object's forward direction, and
  nonpositive values retain the requested facing or travel vector. Both getter
  consumers belong to walking; authoring the tag on a space unit does not quantize
  ordinary ship or craft steering. Land walking coverage remains separate.

- **WMV-53** (qualified loader and motion contract; MV-01..03, BK-01..06,
  FM-01/05, WHE-SQ-02) A selected `TransportUnit` with an effective space locomotor
  is a physical body. Inherited `SIMPLE_SPACE_LOCOMOTOR` uses ordinary ship motion;
  inherited `FIGHTER_LOCOMOTOR` selects solo craft motion independently of the XML
  class. The generic binding retains inherited movement inputs and child overrides:
  speed, turn and roll rates receive the space multiplier, bank angle remains raw,
  ordinary acceleration/deceleration use their overrides, and craft minimum scales
  while craft thrust remains raw. An authored ordinary-ship layer reaches tracking.
  The qualified synthetic transport cases bind both locomotors, exercise an actual
  path-duration change and run a solo craft frame. This does not deploy stock
  transports that the company resolver touched only as metadata (WHE-07/49), or
  establish land movement coverage. Ordinary ship flight still ignores minimum
  speed and thrust, and craft flight ignores the ordinary acceleration overrides.
  The solo craft's no-layer formation upkeep separately binds the member type's
  deceleration override (WMV-42/44); the craft flight exclusion does not exclude
  that formation consumer.

The private E7647 receipts are a fresh accessor cross-reference and caller review.
They establish consumer boundaries, not an original-game runtime measurement.

| Tag | Ordinary ship flight | Craft flight | Other reviewed consumer |
|---|---|---|---|
| `Max_Thrust` | ignored | speed step (FM-05) | optional attack positioning, WMV-40 |
| `Min_Speed` | no speed floor | minimum speed (FM-01) | no-layer formation merging and upkeep, WMV-41 |
| `Max_Lift` | ignored | pitch step (FM-04) | alternate locomotor, WMV-40 |
| `OverrideAcceleration` | acceleration (MV-01) | ignored | generic locomotion outside craft flight |
| `OverrideDeceleration` | deceleration (MV-01) | ignored | formation upkeep, WMV-42 |
| `Minimum_Follow_Distance` | ignored | following separation (WSQ-33) | none in ship flight |
| `Out_Of_Combat_Defense_Adjustment` | ignored | defense modifier (DG-26) | projectile damage reads the maintained modifier |
| `Mass`, `Begin_Turn_Towards_Distance` | ignored | ignored | alternate inertial controller, WMV-45; not implemented |
| `Stopped_Rate_Of_Turn` | ignored | ignored | walking and turn animation, WMV-46 |
| `Min_Speed_Fraction_For_Turn` | ignored | ignored | land path corners, WMV-47 |
| `Space_Full_Stop_Command` | no ordinary Stop gate | no ordinary Stop gate | alternate inertial full-stop action, WMV-50; not implemented |

### XML tags this subsystem reads

Ships: `Max_Speed`, `OverrideAcceleration`, `OverrideDeceleration`, `Max_Rate_Of_Turn`,
`Max_Rate_Of_Roll`, `Bank_Turn_Angle`, `Space_Layer`, `Layer_Z_Adjust`, `Scale_Factor`,
`Custom_Hard_XExtent`/`Custom_Hard_YExtent`, `Custom_Soft_Footprint_Radius`,
`Space_Obstacle_Radius`, `Targeting_Max_Attack_Distance`, `Guard_Chase_Range`,
`Idle_Chase_Range`, `Attack_Move_Response_Range`, `Autonomous_Move_Extension_Vs_Attacker`,
`Disregard_Space_Layer_For_Guard_Attack_Move`; GameConstants `Object_Max_Speed_Multiplier_Space`,
`TurnInPlaceSlowdown*`, `MaxRotationsSpace`, `XYExpansionDistanceSpace`,
`SpacePathfindMaxExpansions`, `SpacePathingTries`, `Wait*`, `OccupationRadiusCoefficientSpace`,
`MinObstacleCostSpace`, `CurrentPathCostCoefficientSpace`, `DestinationSearchRadiusIncrementSpace`,
`SpacePathfindFrameDelayDelta`, `MovementReevaluationFrameCount`, `Space_Guard_Range`,
`FormationMinimumSideError`, `FormationMaximumSideError`, `SpaceIdleMovementSpeed`,
`IdleMovementFrames`, `ShouldUseSpaceIdleMovement`, `Auto_Rotate_For_Space_Targeting`.

Marked `todo` in `docs/tag-coverage/statuses.json`: `Container`/`SpaceUnit`/`Squadron`
`Attack_Move_Response_Range`, `Autonomous_Move_Extension_Vs_Attacker`, `Guard_Chase_Range`,
`Formation_Priority`, `FormationOrder`, `Container/Max_Speed`, `Container/Min_Speed`,
`SpaceUnit/Min_Speed_Fraction_For_Turn`, `SpaceProp/Layer_Z_Adjust` movement tag coverage (legacy EAWR-649), `Idle_Chase_Range`
Presentation tag coverage (legacy EAWR-653). `deferred` movement-constant coverage audit (legacy EAWR-626): `GameConstants/BetweenFormationSpacing`,
`FinalFormationFacingDeltaCoefficient`, `FinalFormationFacingMinimumAngle`,
`FormationMaximumSideError`, `FormationMinimumSideError`, `Max_Formation_Area`,
`Rotate_Formation_Facing_Moves`, `Short_Range_Attack_Formation_Coefficient`. The two side errors
matter only to formations of several members (land, squadron escorts, WMV-12).

### Formation tag spelling

- **WMV-54** (debug build, E7649-01; DB-NOTAG) The whole-image tag-table,
  identifier and formatting-template scan contains no parser spelling for
  `WaitsForFormationFormup`, `Use_Smooth_Formation_Movement` or
  `FormationPriority`. Authored occurrences therefore do not enable a form-up
  wait, a smoothing controller or a priority input. This applies to the newly
  audited space-class rows as well as the earlier ignored rows. The separately
  spelled `Formation_Priority` is parsed; its consumer boundary remains a
  different question below. No replacement toggle is added for an ignored name.

### Formation priority consumer boundary

- **WMV-55** (debug build, E7649-02) The auto-resolve queue sorter orders
  combatants by decreasing formation priority. Its ordinary object representation reduces
  authored `Formation_Priority` to zero or one; company and squadron representations
  preserve the signed integer. The matching lineup update reads `Is_Escort` to
  distinguish primary and escort combatants. The virtual dispatch for both reads
  is matched independently to the corresponding type accessors. These are the only
  readers found, and they are not known to run: the later auto-resolve read found no
  executable caller of the sorter or of the helper that fills the two slots, so the queue keeps its
  gather order (WAR-112) and the current and escort slots stay empty (WAR-113). An
  indirect call at run time is not ruled out (WAR-AR-U01). Do not build a priority
  sort or an escort choice into auto-resolve before that is settled. Both are
  separate from physical tactical slot assignment and a
  launched squadron's escort order. The inspected space formation paths for member
  admission, composition changes, destination mapping, initialization and movement
  properties still establish no numeric priority rule. Coverage stays deferred on
  WAR-AR-U01 and on the remaining mode/representation qualification;
  this bounded caller review does not claim universal absence elsewhere.

### Land formation order boundary

- **WMV-56** (debug build, E7649-03) `FormationOrder` is an unsigned key for the
  land coordinator's same-order destination grouping. The other getter callers
  compare the key for a same-formation collision offset exchange: identical types
  pass that compatibility helper, while different types need equal keys and
  mutually fitting hard extents plus formation spacing. The collision manager is
  constructed or restored only by land mode. These are the getter's complete
  caller paths; none supplies a numeric space slot order. Land grouping and
  collision implementation remain separate gaps.

### Land obstacle tag boundary

- **WOB-01** (debug build, E7654-02) `Obstacle_Width`, `Obstacle_Height`,
  `Obstacle_X_Offset`, `Obstacle_Y_Offset` and `Obstacle_Proxy_Type` are read
  through type-level accessors whose only callers are the land obstacle
  behavior's occupy and release paths, the wall behavior's occupy and release
  paths, and the terrain-texture modification behavior's post-load fixup (the
  proxy-type and vertical-extent accessors are read by the land obstacle
  behavior alone). The occupy path asserts
  the land sub-game-mode, fetches the land terrain and marks passability cells;
  the wall path reads the land mode and the cell array; the terrain-texture
  path reads the land mode. A space battle has no such consumer, so authoring
  these tags on a ship, transport or space dummy type changes nothing in space.
  Land static initialization stays tracked by its own partial rows. This bounded
  caller review covers the type-level accessors only.

## Settled questions from the unverified sweep

Question IDs are retained; these boundaries no longer require a new source read. Opaque evidence IDs identify ignored research receipts. Runtime acceptance and explicitly remaining clauses stay below.

| ID | Sourced disposition | Evidence |
|---|---|---|
| U-01 | In the unpaused logic path, synchronized objects are serviced first, then unsynchronized objects, then the collision system, then the movement coordinator system. This is after object behaviour/hardpoint service and before mode income/player service. | EUS-08 |
| U-02 | Settled by the debug build's constant initializers: `Should_Use_Space_Idle_Movement` defaults to false and `Idle_Movement_Frames` to 5 (WMV-14). | Previously sourced in this walk |

## Unverified, and what would settle it

- **U-03** A retail capture of a ship ordered to attack a unit that then goes into fog
  (WMV-13): the ship should fly to its attack slot around the last seen point and stop there.
- **U-04** A retail capture of a Nebulon-B ordered through a held MC80 (WMV-04) would show the
  pass-through on screen for the owner.
