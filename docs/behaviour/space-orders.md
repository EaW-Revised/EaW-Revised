# Space orders: attacking a target out of range, attack-move and guard

## Applicability

- Product: Star Wars Empire at War: Forces of Corruption, tactical space. P2 gap 1
  (attack approach, attack-move and guard (legacy EAWR-452), target selection and weapon fire, G-W2): a ship
  ordered to attack a target outside its weapon range closes on it; attack-move and guard work as
  in FoC, for the player and for the AI (the tactical AI host's `Attack_Move`, `Guard_Target`, `Attack_Target`).
- Bounded question: how a ship given an attack order on a unit, an attack-move or a guard order
  moves; where it stops; how it keeps station against a moving target; how the player gives each
  order. Weapon choice and fire are [space weapon fire](space-weapon-fire.md) and
  [space targeting](space-targeting.md); the moves themselves are [space movement](space-movement.md).
- Source tags: **research** (the FoC debug build read under the [clean-room rule](../clean-room.md);
  evidence IDs E452-nn are opaque and their map stays private), **data** (`gameconstants.xml`,
  `commandbarcomponents.xml` and the unit XML of the M2 lock), **project** (a remake decision).
  No original-game recording of these orders exists yet (OR-U4).
- Out of scope: squadron craft, which have no space layer and divert on their own (OR-13; a
  squadron's attack-move and guard are [space fighters](space-fighters.md) FO-05 and FO-06); waypoint queues (Alt), the final facing a right drag carries
  ([battle selection](foc-battle-selection.md) O-2, O-6) and abilities. Attacks on one hardpoint are OR-20 to OR-27 (specific-hardpoint attack orders).

## How FoC does it

research E452-03, E452-04, E452-18, E452-23. Every order that moves ships goes to a movement
coordinator: a move names a point; an attack names the target unit (after the attack itself has
set the ship's target); a guard names the guarded unit with an escort flag; an attack-move is a
move with an "attack on path" flag. A space coordinator maps a unit destination onto slots around
the unit (E452-07 to E452-09) and checks its ships every few frames (E452-10, E452-11). Whether a
moving ship may break off to engage something is a separate question the formation answers
(E452-14): in space the answer is always no for a ship with a space layer, so attack-move and
guard differ from a move only for craft.

## Interface

- Inputs: attack (replay opcode 3, or opcode 12 on one hardpoint), attack-move (opcode 6) and guard (opcode 7) commands of the
  unit's owner ([replay-format.md](../replay-format.md#commands)); an attack-move or guard names a
  point and, when nonzero, a unit. The unit's `Targeting_Max_Attack_Distance` (last authored value,
  from the combat table), its motion profile and limits, the target's position, facing, current
  path and hardpoints. `MovementReevaluationFrameCount` (10) and `Space_Guard_Range` (750) from
  `gameconstants.xml`, carried by the motion table's rules.
- State: the order (kind, tick, point, unit) as before, and per unit its last approach mapping's
  prediction frame (state block `APPR`, only after a mapping planned an approach).
- Outputs: the unit's movement plans (MV rules), hence its positions.
- Cadence: the first mapping runs with the order's commands; afterwards the partitioned `orders`
  phase checks each approaching unit every reevaluation interval, after targeting and before the
  tick's commands, and the new paths plan serially in ascending unit ID after the attack turns
  (A-04), as every plan with avoidance does (AV-15).

## Rules

### Player input

- **OR-01** (research E452-02, E452-24, E452-26; data E452-25) A right click orders the selection:
  on a hostile unit an attack, anywhere else a move. With Ctrl held, a click on empty space is an
  attack-move and a click on a hostile unit is an attack (FoC marks it "attack on path", which
  changes nothing for a ship, OR-11). With Ctrl and Alt held, a click on an own unit (or an allied
  unit of community property) that is not selected guards it, and a click on empty space guards
  that point (OR-16); a hostile unit is still attacked. The command bar has Attack,
  Attack Move, Move, Waypoint, Full Stop and Guard buttons, whose default keys are A, T, M, (none),
  S and G; an armed mode does what its modifiers do, turning one mode on turns the others off
  (E452-01), and giving the order disarms it. Alt alone queues a waypoint (not modelled).

### Attacking a unit out of range

- **OR-02** (research E452-03, E452-23) An attack order replaces the unit's movement: its
  coordinator's destination becomes the target unit. This supersedes MV-23's "movement unchanged":
  a moving ship given an attack order stops following its old path (OR-05).
- **OR-03** (research E452-06) The approach distance is the unit's `Targeting_Max_Attack_Distance`
  plus the target's hard extent (the smaller of its X and Y extents, or its soft radius when a
  hardpoint is aimed at). The remake uses the loaded, scaled movement footprint; a synthetic
  profile without one falls back to its collision half extents. A unit without an attack distance
  has approach distance zero.
- **OR-04** (research E452-07, E452-11, E452-19) The unit is in range when its planar distance to
  the target's aim point is at most its attack distance plus the target extent, inclusive: A-04's test and aim point
  (the target's live targetable hardpoint nearest the unit, else its position). The attack distance here is the
  targeting attack range, `Targeting_Max_Attack_Distance` x (1 + the unit's fire-range bonus) (WFR-01; debug build: the
  formation's in-range, shortened-path and attack-move tests call the targeting own-reach test); OR-03's approach
  distance takes the bare `Targeting_Max_Attack_Distance`. A hardpoint aim
  adds the soft radius. A centre aim adds the hard X extent when the absolute cosine of the
  target's facing and incoming bearing exceeds 0.7071, otherwise its hard Y extent (AT-10), in
  their single-axis form: a model-box ship's length half bow-on, its beam half beam-on (A-07).
  OR-03's approach distance reads the pair form (AV-05), as in the debug build.
  FoC also rejects a
  unit closer than `Targeting_Min_Attack_Distance`; no M2 ship authors it and it is not loaded.
  No weapon range enters this test or OR-03's distance: in the original a ship whose hardpoint ranges were
  all cut to 3000 moved exactly as with its own 8250, where it could fire and where it could not (rig, 2026-12-22, a
  Remake 4.0 ship with attack distance 4900 against a Star Destroyer).
- **OR-05** (research E452-07, E452-08, E452-09) A mapping of a unit: when it is in range it holds,
  dropping its path where it is like a stop (MV-22) and staying at rest if it is (*project:* a turn
  in place under way, A-04's, carries on; FoC's handling of it is not traced); otherwise it gets
  the approach slot: the point 0.9 × the approach distance from the target's predicted position
  (OR-07), on the planar line from that position towards the unit, and plans a move there (MV-10 to
  MV-19; with avoidance rules AV-10 to AV-15). With tracking, OR-28 places an occupied slot
  before the path search. A unit on the target's own XY gets the predicted position,
  which moves nothing (MV-03).
- **OR-28** (debug build; project adaptation) An approach slot has room when a square of the unit's occupation
  radius (FM-04: 1.2 times the hard radius plus 0.2 times the turn radius at full speed), facing +X, meets
  nothing in the unit's own dynamic layer or the static layer from the planning frame through frame 2^32 and the
  point is on the map (MV-52). The turn radius makes this far larger than the hull of a slow-turning ship: about
  8500 for a ship with half extents 4086 by 1124, speed 6 and a turn rate of 0.02 degrees per frame. The hazard filter
  is the movement context's, read where the target and the unit are now: a nebula, ion storm or asteroid field
  blocks a slot unless the target or the unit already stands in one of that kind.
  The search starts on the ring of OR-05's slot. On a ring it tries the direct line, then alternates left and right
  in steps of 4 degrees below a quarter turn with 1.02 times the radius; if nothing is free it tries steps of 5
  degrees with the radius itself, below the arc tangent of radius over ring distance. A blocked ring gives way to
  one nearer the target by the radius, 200 and the radius again; a distance under one radius on the unit's side
  becomes one radius beyond the target. The search ends when it is further beyond the target than the largest
  distance it restarted from on the unit's side, so a ship whose radius exceeds half its first ring tries that ring only. A ring whose half
  circumference is shorter than the radius holds no slot.
  Without a slot the unit keeps the place around the target it already had, or, on an order's first mapping, plans to
  the target itself; the open position search (AV-19) and the path search then decide whether it moves. In a field of
  obstacles both can fail, and the ship stays where it is, in reach or not. An attack path is not cut short at attack
  range in space (it is on land).
  Rig, 2026-12-22, that ship (occupation radius about 8500) and a Star Destroyer, both at rest before the order, on a
  map without obstacles: with the target in range (3618 and 4740 dead ahead, 4768 abeam) it stood exactly still for
  the 60 s watched (OR-05); from 7000 dead ahead it closed in on a straight line, 484 in 27 s. Ours holds at 5000 dead
  ahead and from 7000 closes in about 575 in the same time, bending 7 degrees off the line. On a map with 31 huge
  asteroid fields the original's ship stayed where it was at 7000 too.
  Slot queries run in the existing per-layer search lanes, before an immediate or sliced path search, without
  changing planning barriers or cadence. The remake maps each unit on its own, as the original maps a group of
  one (OR-U1); `Targeting_Min_Attack_Distance`, which moves a ring outwards, is not read here.
- **OR-06** (research E452-10, E452-11, E452-22) The first mapping runs with the order and plans
  from the next frame, like a move (MV-02). Afterwards the unit is checked every
  `MovementReevaluationFrameCount` frames (10) counted from the order's tick: it keeps its movement
  while it is in range now (OR-04), or while the end of its current movement lies within the
  approach distance of the target's predicted position (OR-07); otherwise it is mapped again
  (OR-05). The end of its movement (research E452-11, E662-01) is its tracked prediction past its
  last frame: where its path leaves it (the last frame before the path's last node, MV-32; AV-02),
  or where it is when it has no path. A ship flying a path to a slot in range is therefore never
  re-planned on the way: it plans once per mapping and flies the path it got, detours included. So a ship flies to its slot and stops
  there, inside its attack distance; when the target leaves that distance, the ship closes again
  within ten frames of the next check; when it arrives at rest in range, A-04 turns it to bring its
  weapons to bear. FoC starts each coordinator's checks at a frame given by its ID (OR-U2).
- **OR-07** (research E452-12, E452-13, E452-27) The predicted position is where the target will be
  at the prediction frame on its own planned path (its position when it has no path or the frame
  has passed). The prediction frame is the current frame plus the whole frames of t, where t solves
  |D + V t| = s t for the first nonnegative meeting: D is the target's position minus the unit's,
  V the target's facing (planar) times the top node speed of its current path (zero at rest or
  turning), s the unit's maximum speed after lost engines (HD-11). With |V|² − s² below 0.0001 in
  magnitude the equation is taken as linear. t is then reduced to t × (1 − approach / |D|), and to
  zero when |D| is less than the approach distance. With no meeting the prediction frame is the
  current frame. FoC clamps the predicted position to the map bounds; the remake has none there.
  The check of OR-06 uses the prediction frame of the unit's last mapping.
  For a destination with a bound attachment, the static prediction reader starts from that
  attachment's world position, falling back to the parent position without a bound attachment
  (debug build EFA-01; OR-24, OR-25). The remake uses its resolved aim for footprinted types in
  the none/static layer, and for a footprint-less target without motion. Both the mapped slot
  and the movement-end test use that point. Guards keep the parent position. Footprinted moving
  space layers retain tracked parent prediction; footprint-less movers preserve the existing
  motion-presence fallback (OR-U13). Evidence tags EFA-nn are opaque debug-build IDs whose map
  stays private.
  Ordinary input initially supplies no attachment; the movement coordinator chooses the first
  member's best attachment when the destination has none or its attachment is destroyed, and
  publishes it to matching formation destinations before subsequent mapping (EFA-02/03).
  The point reader itself does not replace a destroyed attachment: it reads the authored bound
  point until that publication (EFA-04). The remake retains its existing OR-U2/OR-24 boundary:
  it maps the resolved live aim on the order tick and resolves it again at OR-06 checks, rather
  than retaining the native coordinator's attachment identity and allocated phase.
  The station body does not require an approach around it for line of fire: a shot that
  collides with its intended parent routes damage to the aimed attachment (DG-39), including
  a far-side one. Hazard avoidance remains WHZ-06/07; fields and solid asteroids keep their
  existing path filters and retries.
- **OR-08** (research E452-11; debug build) An approach ends when the order is replaced (A-03
  extends to attack-move and guard), or when its target is dead, gone or, for an attack, no longer an
  enemy. Losing sight of the target drops the ship's lock (T-01), not the order: the order keeps
  its target and hardpoint, so once the owner sees the target again the checks of OR-06 resume and
  the ship locks it again (OR-12). A target the unit's owner does not see (fogged, or stealthed and
  the unit cannot target stealth) is not followed. Instead (WMV-13) the order's point is where the
  owner last saw it plus the unit's own place from it: the offset of its approach slot from the
  predicted position it was mapped on (OR-05, OR-28), or of where the unit stood when the order
  found it in range. Each mapping sets that offset; the target moving in sight does not. Once the
  unit's movement has ended less than 40 units from that point in the plane (a strict test: exactly 40 keeps
  the order; debug build), the order becomes a move to
  where the unit stands and the unit drops its attack target. Further away it plans a move there.
  An order given on a target its owner does not see is mapped on where that target is, and that is
  also its first last seen position (debug build: the formation's record is empty on its first
  frame, and the fog test is only made against a filled record). So a ship in range of an unseen
  target gives the order up on the next frame, a repeated order the same way, and one out of range
  flies to its slot and gives up there unless it sees the target on the way. Evidence: debug build,
  the slot mapping, the formation's frame and the targeting service. The player's, the scripts' and
  the AI's attack orders all take this route, and its fog test does not exempt an AI player.
  Project choices: the move to the point is planned at the order's checks (OR-06), where the debug
  build plans it as soon as the movement has ended. The offset is measured from the target's centre;
  the debug build's last seen position is the aimed hardpoint's once its coordinator has picked
  one, so against a moving ship its point lies off by that hardpoint's place on the hull. The
  debug build treats a target that cloaks in plain sight differently (it measures the point from the
  attacker itself); the remake keeps the last seen position for it.
  A **squadron's** attack order ends by the same test, but its point is the last seen place itself and
  the order can outlast many flights there: FO-03 ([space-fighters](space-fighters.md)).

### Attack-move

- **OR-10** (research E452-02, E452-18) An attack-move is a move with the "attack on path" flag,
  for the player and for the Lua `Attack_Move` of a unit or task force.
- **OR-11** (research E452-14 to E452-17, E452-20) In space, a unit whose type has a space layer
  (capital, frigate, corvette, super capital) never breaks off a move for a target: the formation's
  diversion test refuses it unless the type sets `Disregard_Space_Layer_For_Guard_Attack_Move`,
  which no FoC XML does, so its targeting scan range stays its attack distance and a candidate out
  of range is not suitable. A ship on attack-move therefore flies exactly its move, firing at what
  comes into range through its own target choice and opportunity fire (T-05, W-04). It does not stop
  to fight and there is nothing to resume. The remake plans a ship's attack-move to a point as a
  move, group moves included (FM-01 to FM-10).
- **OR-12** (research E452-18, E452-07; debug build) An attack-move towards a unit (the AI's
  `Attack_Move(unit)`) approaches it as OR-02 to OR-08 do, with the "attack on path" flag. Giving
  the order does not make the unit the ship's target, but the order names it without the escort
  flag, so it is the formation's attack target: at the start of every targeting turn, a ship that
  holds no locked target locks it as soon as it can fire at it, before its own choice. The test is
  the squadron one (WSQ-41): alive, hostile, out of limbo, an admissible type, a special weapon
  only as a star base, within the ship's attack reach and outside its minimum distance; the ship
  must also see it (fog and cloak), and until it does it keeps its own choice. A ship
  marked against opportunity fire (POF-02) locks it too, as that mark only stops its own scan.
  Without a locomotor (T-08), a ship that loses sight forgets its lock but continues its ordered approach.
  A ship's plain attack in space takes the same route: the order itself only unlocks the ship's
  current target and hands its target to the weapon hardpoints that hold fire while targeting
  (space-weapon-fire A-01, A-02). This rule locks it, with the hardpoint the order names, as soon as
  the ship can fire at it, and again when the ship loses the lock while the order stands (T-01: the
  target left its sight).
  Until then the ship fires at what its own choice picks. At rest it turns toward that
  destination's centre using WMV-20, even before it locks it. Moving ships retain their path
  heading. Squadrons keep FO-05 (not changed here). Evidence: in the debug build the Lua attack-move
  gives its order the object as target with the attack flag, the formation's attack target is an
  order's enemy target without the escort flag, and the space targeting service locks it first.
  The retail bench agrees (Underworld M09, 2026-12-09): the player's starting frigates are marked
  against opportunity fire, so no scan picks them (POF-02), yet the Empire's capitals, sent at them
  by the Empire AI's `Destroy_Unit` plan (`Attack_Move` of the target), fire about 480 shots in
  each 30 seconds at them from 30 seconds in.
- **OR-13** (research E452-14, E452-15; data) Craft, which have no space layer, do divert: within
  `Attack_Move_Response_Range` of their path on attack-move, `Guard_Chase_Range` when guarding and
  `Idle_Chase_Range` otherwise, each extended by `Autonomous_Move_Extension_Vs_Attacker` against a
  unit threatening them or the guarded unit. The remake diverts the squadron as one, by its FT
  scan with these ranges (space-fighters FO-05, FO-06); the extension against a threatening unit
  and each craft's own diversion are not implemented (the fidelity list).

- **OR-29** (debug build; retail bench, tactical-ai WTA-27) The AI's attack positioning diverts a
  ship attacking or attack-moving on a unit to its attack position without replacing its order. The
  debug build pushes a position move on top of the formation's order and pops it once the formation
  has got there, so the order underneath, and with it the formation's attack target, stays all the
  way. The sim records the diversion (replay opcode 66, the point) and applies it to a unit whose
  order is an attack or attack-move on a unit. The unit plans a move to the point, as a ship plans
  an attack-move to a point (OR-11), and keeps its order, target and lock, so it goes on locking
  the target on the way (OR-12). While it flies the detour it makes no approach checks (OR-06).
  Once its movement there has ended (no plan left, no group wait, no path search running), the
  detour ends and the approach resumes at the order's next check. A later detour replaces the
  point; any other order ends it. Other units ignore it: one without such an order, a squadron
  container or craft (a squadron still gets an attack-move to the point, FO-05), one that cannot
  move, and one whose locomotor a script suspended (the debug build's diversion leaves a formation
  with a suspended member as it is). Project choices: the approach resumes at the next check rather
  than at once (at most one reevaluation interval later), and the detour ends where our movement
  ends, where the original pops it once the formation reaches its destination.

### Guard

- **OR-14** (research E452-04, E452-06, E452-07, E452-11) A guard order gives the unit the guarded
  unit as its destination with the escort flag. Its approach distance is the smaller of the unit's
  attack distance (OR-03) and `Space_Guard_Range` (750); its in-range test is the planar distance
  to the guarded unit's position (not an aim point), inclusive; no minimum distance applies. It is
  mapped (OR-05) and checked (OR-06) like an attack: in range it holds; otherwise it plans towards
  the slot at 0.9 × that distance on the line to itself. Every M2 ship authors an attack distance
  of at least 800, so each follows the guarded unit to 675 units whenever it has drifted more than
  750 from it and its current movement does not bring it back within 750.
- **OR-15** (research E452-14) A guarding ship does not chase the guarded unit's attackers (OR-11);
  it fires at what comes into range. Its leash is the 750-unit guard range. `Guard_Chase_Range`
  (1000 on the M2 ships) applies to craft only (OR-13).
- **OR-16** (research E452-24, E452-14) A guard of a point is a move with the escort flag; in space
  a ship moves there (OR-11). The remake plans it as a move.
- **OR-17** (project; research E452-24) A guard or attack-move may name any live unit, own, allied
  or hostile, except the ordered unit itself, which is rejected with `target_is_unit`; FoC's input
  only offers units outside the selection. A named unit that is not live rejects every listed unit
  with `target_not_live`. The guard ends as OR-08 says when the guarded unit dies.

<a id="attacking-one-hardpoint-531"></a>

### Attacking one hardpoint

Evidence tags HO-nn are opaque IDs from the FoC debug build; their map stays private.

- **OR-20** (research HO-01, HO-02, HO-11, HO-12, HO-13) An attack order carries the target unit and,
  optionally, one hardpoint of it; without one it is an attack on the unit. FoC records the hardpoint by
  its name's checksum (zero for none) and finds it on the target when the order runs; the remake names
  it by its index in the target type's HardPoints list, as damage and shots do. The player gives it by
  right-clicking a hardpoint reticle ([world UI](foc-battle-world-ui.md) WU-30, WU-41): the reticle under
  the pointer replaces the picked object, and the order's target is the reticle's unit. An armed attack
  mode and Ctrl (OR-01) give the same order over a reticle. The reticle is only shown for enemy and own
  units; only a hostile unit's hardpoint is attacked (a click on an own unit's reticle is a plain click
  on that unit). Only the reticle names a hardpoint (debug build: the click's hardpoint comes from the
  reticle test alone; the pick under the pointer yields units, walk 8 WSU-10, WSU-11), so a click on the
  hull or on a hardpoint's own mesh is an attack on the unit. On the left double click a reticle under
  the cursor stands for its ship too (walk 8 WSU-18). The ordered hardpoint's shots take the aimed
  route of [space damage](space-damage.md) DG-39: they damage that hardpoint whatever mesh they meet
  (C-13).
- **OR-21** (project) The order names a hardpoint of the target type's list that is targetable and still
  stands; otherwise every listed unit is rejected with `hardpoint_invalid` (FoC's input only offers
  standing reticles). A target that is not live, or is not hostile, rejects as before (OR-17 rules).
- **OR-22** (research HO-02, HO-03, HO-10) Every ordered unit takes the hardpoint with its target: its
  hardpoint weapons and its object weapon aim at it. A squadron takes the order through its team, and
  its craft each aim their weapon at the hardpoint (space-fighters FO-01, FO-03). Capital ships and
  squadrons therefore treat the order alike.
- **OR-23** (research HO-04, HO-06) The hardpoint lasts while the order's target is the unit's
  player-ordered target and the hardpoint stands. When the hardpoint is destroyed a weapon that had it
  forgets it, and the unit goes on attacking the unit; when the target changes, dies or another order
  replaces the attack, the hardpoint goes with it.
- **OR-24** (research HO-04, HO-05) With no ordered hardpoint (or after it dies) the unit picks the
  target's hardpoint as for any attack on the unit. FoC picks the standing hardpoint whose type has the
  attacker's lowest priority, the nearest on a tie, and the nearest one for an attacker with no
  priorities; the remake takes the nearest live targetable hardpoint from the shooter (W-rules,
  OR-U7). An object without a locomotor keeps the hardpoint it took with its scanned target
  (space-weapon-fire T-09). A ship holds the pick and hands it to its weapon hardpoints, and picks
  again through its formation when it is destroyed (space-weapon-fire T-10).
- **OR-25** (research HO-07, HO-08, HO-09, HO-18) A weapon ordered at a hardpoint aims at that
  hardpoint's position and nowhere else: it fires only when the planar range reaches it and the shot's
  led point is inside its firing arc. A hardpoint no weapon can bear on is not fired at, and FoC
  substitutes no other point; the weapon's opportunity fire is the same as for an attack on the unit
  (its `Allow_Opportunity_Fire_When_Targeting`). The turn toward the target (A-04) and the approach
  checks of OR-04 to OR-06 measure to the ordered hardpoint while it stands.
- **OR-26** (research HO-13, HO-14, HO-15) After the order the ordered reticle flashes with its
  tracked art for 60 render services, half size for the first three, then toggling every third. The
  cursor is the attack cursor as for any hostile unit; FoC has no hardpoint cursor (the repair cursor
  is for the player's own damaged hardpoints only). FoC also speaks a hardpoint-type line and flashes
  the target; the project speaks the usual attack line (OR-U8).
- **OR-27** (research HO-17) FoC's plan scripts can order a hardpoint type (`Attack_Target`'s hardpoint
  argument); its only plan that does is `systematicdisable`, whose category keeps it off. The remake's
  AI issues no hardpoint attacks (OR-U9).

## Project choices

| Rule | Choice |
|---|---|
| OP-01 | Replay opcode 6 is attack-move and opcode 7 guard, each with an int64 point (x, y, z raw) and a uint64 unit: the unit is zero for a point order, and an order that names a unit keeps no point (its units store none, whatever the command carries) ([replay-format.md](../replay-format.md#commands)). They are additions to format version 2: files without them are unchanged. |
| OP-02 | Each unit is mapped and checked on its own, from its own position; FoC maps a coordinator's ships of one layer together, spreading them on an arc around the target from their centroid (OR-U2). Ships of one order that share a slot are separated by the destination search (AV-19). |
| OP-03 | The checks of OR-06 run in the partitioned `orders` phase: each approaching unit reads the moved units with this tick's targets and writes only its own slot. The new paths plan serially in ascending unit ID after the attack turns and before the tick's commands, because each plan submits a prediction the next one plans against (AV-15). Results are identical for any worker count. |
| OP-04 | The `APPR` state block holds each unit's last mapping frame only after a mapping planned an approach, so replays whose attack orders never close on a target keep their hashes. |
| OP-05 | An attack on a hardpoint is replay opcode 12 (an attack, the target and the hardpoint index; [replay-format.md](../replay-format.md#commands)); an attack on the unit stays opcode 3. The ordered hardpoint enters the order's reserved word, the unit's combat record and a squadron's `SQST` record only when set (index plus one), so every session without a hardpoint order hashes as before. |
| OP-06 | The `SEEN` state block holds, for each unit whose order names a unit, where its owner last saw that unit and the unit's own place from it (OR-08; [replay-format.md](../replay-format.md)). The tactical checkpoint saves both (child-state version 9). A squadron's container has an entry for an attack order only, with a zero place (FO-03). |

## Cases

- **C-01** (OR-05, OR-06) A ship with attack distance 800 and top speed 3 at rest at (0, 0) facing
  +X is ordered at tick 0 to attack a stationary enemy at (3000, 0): it plans a move to (2280, 0) from
  frame 1, stops there at rest and later fires; it never stands farther than 800 from the target
  once it has stopped.
- **C-02** (OR-05) The same ship ordered to attack an enemy at (500, 0) keeps its movement (at rest)
  and turns toward it as A-04 says, without moving.
- **C-03** (OR-06, OR-07) The enemy of C-01, once the ship has stopped, moves away along +X: within
  ten frames of it leaving 800 units the ship plans a new approach and closes again.
- **C-04** (OR-14) A ship guarding a friendly that moves 3000 units away follows it, and stops 675
  units short of the friendly's position at its prediction frame.
- **C-05** (OR-11) An attack-move to a point plans exactly the path of a move to that point.
- **C-06** (OR-17) A guard naming the ordered unit is rejected with `target_is_unit`; one naming a
  dead unit with `target_not_live`.
- **C-07** (OR-06; stable capital-ship attack approach) The two Tartans of S-29, ordered to attack a stationary corvette 3000 units
  away, are each mapped once: their checks find the ends of their paths in range, so they fly the
  paths planned from the order to their slots without re-planning, and their headings swing no
  more than those paths' own detours do (no swing every check).
- **C-08** (OR-20, OR-25) A shooter ordered to attack the hardpoint abeam on a target with three
  standing hardpoints fires every shot at that hardpoint, though the one amidships is nearer.
- **C-09** (OR-23, OR-24) When the ordered hardpoint of C-08 is destroyed the shooter keeps its attack
  on the unit and its shots go to the nearest standing hardpoint (a ship: the one it then holds and
  hands to its weapons, space-weapon-fire T-10).
- **C-10** (OR-25) A hardpoint outside every weapon's firing arc is not fired at, and the shooter fires
  at no other hardpoint of that target.
- **C-11** (OR-21) An attack naming a hardpoint the target's type lacks, or one already destroyed, is
  rejected with `hardpoint_invalid`.
- **C-12** (OR-22) A squadron ordered to attack a frigate's hardpoint has each craft's shots go to it,
  and to the nearest standing one when it is destroyed.
- **C-13** (OR-20, OR-25; DG-39) A shooter ordered onto the farther of a corvette's two hardpoints,
  with the hull's mesh in front of both, damages that hardpoint until it is destroyed; the hull and the
  nearer hardpoint (which an attack on the unit hits) take nothing meanwhile.
- **C-14** (OR-04 to OR-07, OR-25) A capital ship attacks a static station whose only standing
  attachment is beyond the centre. Ordinary and explicit attacks map to the attachment's
  range slot on the order tick, retain that path through reevaluation, reach range, fire and
  damage the attachment. Every tick agrees on 1/2/4/8 workers. Controls cover an object
  attack-move, a rotated attachment, parent-position guard and moving-layer prediction, and
  reapproach after the selected attachment dies while a farther one survives. A moving target
  on a real path predicts the same parent slot with or without an attachment. Static targets
  without hardpoints, or with all hardpoints destroyed while their hull survives, use the parent
  fallback; native retained-state closure for the latter mod-authored case remains unverified.

## Unknowns

- **OR-U1** OR-28 is the original's mapping for a single ship. For a group the debug build also chooses a common
  starting angle, lays the ships side by side on the arc with 1.02 times their summed radii, ignores the group in the
  collision queries while checking its mapped slots, and moves the rest of the group to the next ring. The
  remake keeps independent mappings that see each other's tracked predictions. OR-U2's coordinator grouping is
  needed for those rules; tracked by group attack-slot layout (legacy EAWR-6278).
- **OR-U2** FoC checks a coordinator's ships by layer (corvettes, frigates, capitals, super
  capitals) at frames staggered by coordinator ID, remaps a whole layer when any ship needs it, and
  staggers the new plans by `SpacePathfindFrameDelayDelta`; the remake checks each unit at its
  own order's interval.
- **OR-U3** Settled by walk 4's WMV-13 (debug build): a ship that loses sight of its order's unit
  flies to its own place from the last observed position and drops the target there (OR-08). A dead target still ends
  the approach with the unit's current movement.
- **OR-U4** No rig recording of an attack on a target out of range, an attack-move or a guard
  exists; the rules rest on the debug build. A recording (fog off) of a corvette ordered to attack a
  frigate 3000 units away, and of a guard of a moving frigate, would confirm the stop distance and
  the check interval.
- **OR-U6** `MovementReevaluationFrameCount` (10) and `Space_Guard_Range` (750) come from
  `gameconstants.xml` through the unit tables (`units::motion_table`, required constants); the
  motion rules' literals are only the defaults of a table built by hand. Reading them adds the two scalars to
  the content identity, so the pinned game identities (m2-start, S-15, S-28, S-51) are stale until
  the batch regeneration; with the stock values (10 and 750) no behaviour changes.
- **OR-U5** FoC aims the approach at its best target hardpoint (G-W3) and adds the target's soft
  radius; the remake adds the loaded soft radius and measures to the nearest live hardpoint, as A-07 (or to the ordered
  hardpoint, OR-25).
- **OR-U7** FoC re-picks a hardpoint by the attacker's priorities per hardpoint type (OR-24); the
  remake has no such table and takes the nearest. For a unit on its default priority set this is
  FoC's rule (debug build: a type the set does not list ranks last, so all standing hardpoints tie and
  the nearest wins; data: no default set lists hardpoint types). Open only for sets swapped in at run
  time (the AI's hit-and-run; attack-move if the engine applies its set: unverified).
- **OR-U8** FoC's acknowledgement for a hardpoint attack is a per-hardpoint-type speech line, which is not
  modelled. A hull-target attack gently flashes the target unit; a hardpoint-target attack keeps only
  its reticle feedback (WU-42, WU-61).
- **OR-U9** The AI's `Attack_Target` hardpoint argument is not bound (no shipped plan runs it).
- **OR-U10** Whether the reticle is also clickable while the pointer is over the icon of a squadron
  whose craft overlap it, and what a left click on a reticle selects, rest on WU-41's project choice.
  The left double click tests the reticle before the icon as the single click does (WSU-18 names the
  reticle, not its order against the icon's WSU-38): unverified.
- **OR-U11** FoC also passes the reticle's hardpoint to a targeted ability clicked on it (ion weapons, energy drain and stun, space
  abilities AB-61); the remake's ability click aims at the unit (no hardpoint) for now.
- **OR-U12** Resolved by collision-mesh picking (collision-mesh and override-sphere picking, WSU-10 to WSU-12): a reticle-free click
  tests the hull and attached hardpoint meshes and picks their owning unit (OR-20), with the same
  pick for selection, double click, right-click targeting, hover and ability aim. A click inside
  the box but off those meshes misses unless the override sphere covers it; types without mesh
  geometry retain WSU-11's box fallback. Remaining picking limits are listed in
  [battle selection](foc-battle-selection.md).
- **OR-U13** Footprint-less movers retain the existing parent path prediction. The debug build
  branches on the authored space layer instead, including none/land; the remake's motion-presence
  fallback lacks that layer distinction. This pre-existing gap is outside the static station
  attachment correction.

### OR-28 with DEV-66

When Keep fleets together is enabled, both arc passes use the ship's parking room and test resting ships of the same layer as in AV-19. Use the bearing from the ship to each candidate. Scale angular steps by the side share after the hull floor, rounding down to whole degrees with a minimum of two. The signed arc order, hazard filter and time windows remain unchanged. The route checks the final node against resting ships and retries once with full circles if its last turn makes the slot unsafe.
