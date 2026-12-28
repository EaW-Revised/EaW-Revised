# Walk: fighter and bomber squadrons, per frame

## Applicability

- Product: Star Wars Empire at War: Forces of Corruption, tactical space. The subsystem walk of
  2026-09-29 (walk 1 of the coordinator's list): every rule the FoC debug build applies to a
  squadron and its craft each frame, in evaluation order, with the gaps against the remake.
- Sources: **debug build** (the FoC debug executable with symbols, read under the clean-room rule;
  evidence IDs EWSQ-nn are opaque and their map stays private), **recording** (the fidelity traces
  of [tests/fidelity](../../../tests/fidelity/README.md)), **data** (a tag or value in the FoC XML),
  **unverified** (not settled by either). Earlier evidence families (E75, E457, E452, FS) keep their
  meaning from [space-fighters](../space-fighters.md).
- Out of scope, recorded only as an interface: what targeting does inside its scan (walk 3,
  weapons, and [space-targeting](../space-targeting.md)); the formation and movement-coordinator
  code that plans a squadron's path, its escort and its diversions (walk 4, movement); hyperspace
  arrival; land bombing runs. The spawner side of launch is covered by FL-01 to FL-11 and is only
  compared here.

## Scope

- **Objects.** A squadron is a team container (the object `Squadron_Units` builds) plus its craft.
  The container carries the team service and a team locomotor; each craft carries the fighter
  locomotor, a targeting service and its weapons. A carrier or station carries the spawner
  (`SPAWN_SQUADRON`).
- **Cadence (debug build, EWSQ-02).** The craft's locomotor, the craft's targeting and the team
  service are each serviced every logical frame (1/30 s). The spawner is serviced every 30 frames
  (FL-01).
- **Entry points in the frame, in words.** Every object is serviced in its manager's service
  registration order, and each of its due, enabled services in attachment order.
  The 2026-10-08 follow-up corrects the earlier creation-order inference:
  [FS-18/19](../frame-service-schedule.md#squadron-order-rules) establishes that an ordinary
  launch creates craft before the container but front-registers each, so the container runs
  first, then members in reverse creation order, with the first-added leader last.
  Re-registration, late addition and restore retain UFS-14; roster traversal is a separate list.
  Per craft, the locomotor service runs
  the rules WSQ-01 to WSQ-40 below; per craft, the targeting service runs WSQ-41 to WSQ-46; per
  container, the team service runs WSQ-47 to WSQ-53 and the team locomotor WSQ-54.
  A specialized StarViper container additionally authors targeting and Buzz Droids:
  FS-23/FC-51 retains an admitted point-special request on that holder and retries it
  on its targeting turn. Ordinary member target sharing is not per-member ability
  activation; range failure does not drop that admitted request (FD-32/FSC-33).

## Rules, in evaluation order

### The craft's locomotor service (every frame)

- **WSQ-01** (debug build, EWSQ-01) A craft in hyperspace is serviced by the hyperspace rules only
  (not M2). Otherwise the service first runs the flip upkeep (WSQ-24), then the grid upkeep
  (WSQ-02), then the state's service (WSQ-03).
- **WSQ-02** (debug build, EWSQ-01) Grid upkeep, for a craft in a squadron:
  - unless the craft's state is idle, the squadron gives up its idle-grid cell (WSQ-49);
  - unless the craft's state is directed combat, the squadron gives up its combat-grid cell
    (foc-battle-world-ui WU-25);
  - unless the leader's state is directed combat, the squadron's "in the combat grid" flag clears
    (the world UI's icon grid, WU-25).
- **WSQ-03** (debug build, EWSQ-01) The craft's state picks the service. States: none, moving,
  idle, directed combat, dead stop.
  - *None*: if the squadron's formation has an attack target, the state becomes directed combat
    and WSQ-13 runs; otherwise combat ends (WSQ-21), the state becomes moving and WSQ-10 runs.
  - *Moving*: the same test; with an attack target it switches to directed combat, else WSQ-10.
  - *Idle*: WSQ-04. *Directed combat*: WSQ-13. *Dead stop*: WSQ-38.
  - A craft is created idle, its hold point its container's position (WSQ-58).

### Idle

- **WSQ-04** (debug build, EWSQ-03) An idle craft is out of combat: its defense takes the type's
  `Out_Of_Combat_Defense_Adjust` (space-damage DG-26). The same holds while moving (WSQ-10) and in
  a dead stop (WSQ-38); directed combat sets it to 0 (WSQ-13).
- **WSQ-05** (debug build, EWSQ-03) A craft outside any squadron idles by itself: no turn, pitch
  back to level, speed toward the GameConstants `SpaceIdleMovementSpeed` as loaded, not scaled by
  `Object_Max_Speed_Multiplier_Space` (debug build, the teamless branch of the fighter idle service: the
  constant's getter result goes straight to the speed adjust, with no multiplier on the way) (legacy EAWR-8117).
  Stock FoC and BFC author 0.0, so the craft slows at its thrust and then stays still; without the tag
  the debug build's initializer is 1 (debug build, the game-constants reset) (legacy EAWR-8117). It uses 0 where its position
  is off the map (space-movement MV-52). In one game-mode type it uses the craft's current minimum speed
  instead. A type with the fighter locomotor that is no Squadron (a solo craft, e.g. a modded carrier
  hull, or an escort with `Number_per_Squadron` 1) is such a craft; the branch depends only on the
  missing team, not on `Is_Escort` or `Number_per_Squadron`. It never circles a hold point
  (legacy EAWR-8117). The remake reads the loaded value (an authored negative value is clamped to 0 with a load
  note) and 0 off the map; the game-mode minimum-speed case is not modelled. This is the
  service of an *idle* craft: a guard or attack-move of a unit (space-fighters FM-28 included) makes a
  solo craft fly to that unit as a squadron does (FM-20), never at the idle speed (legacy EAWR-10528).
  The debug build ends a team-less craft's move when its path ends and returns it to the idle
  service. Whether a standing guard order of a stationary unit then gives it a new path is not
  established; the remake keeps it circling for as long as the order lasts.
- **WSQ-05a** (debug build, team creation in the object manager) Placement forms a team when the
  first created member's type authors `Create_Team`; the container is its `Create_Team_Type`, or the
  generic `Team` (CONTAINERS.XML: `TEAM, SELECTABLE, UNIT_AI, TEAM_LOCOMOTOR`) when it names none
  (space-visibility V-03, destruction-survivors DS-05). This holds for a single ship: a Remake hero ship
  inheriting `Create_Team` from `Spacecraft_Base` is a team of one, so it is not the team-less craft of
  WSQ-05 and idles by WSQ-06 (legacy EAWR-10528). The remake keeps one entity for it (WHE-SQ-02) and marks
  its flight profile. The container reveals as any squadron's does (space-visibility V-03).
- **WSQ-06** (debug build, EWSQ-03; space-fighters FM-20) A squadron craft idles around the
  squadron's hold point, which is the leader's desired position (after WSQ-50, the centre of the
  squadron's idle cell). With `d_self` the craft's planar distance to the hold point and `d_lead`
  the leader's, floored at 1 (`d_lead` only; `d_self` is not floored, and a craft exactly on the
  hold point takes the offset (1, 0, 0) instead, so `d_self` is never zero):
  - if `d_lead` is under 90, the wanted speed is 0.5 x `d_self` / `d_lead` (every craft, the
    leader included: the leader crawls at 0.5 units a frame, a far follower flies faster, with no
    cap), and the leader aims 60 units out from the hold point along its own bearing from it,
    turned by 10 / `d_self` radians, so it circles;
  - otherwise the wanted speed is the craft's current minimum speed (WSQ-12);
  - a follower always aims at the leader's position plus 40 frames of the leader's velocity plus
    three quarters of its slot less the leader's slot (WSQ-51);
  - the debug console's preserve-height toggle keeps the aim at the craft's own height (off by
    default; not modelled).
  The craft then steers around ships (WSQ-35) or else heads for the aim (WSQ-25) as an idle craft
  (no loop, WSQ-26), and moves by its velocity (WSQ-40).
- **WSQ-07** (debug build, EWSQ-03) After it moves, an idle craft whose squadron's formation has a
  live attack target switches to directed combat for the next frame.

### The idle grid (the anti-stacking rule)

- **WSQ-08** (debug build, EWSQ-23, EWSQ-24) FoC lays an idle grid over the map's bounds: cells of
  120 units, rows along Y from the bounds' low corner, odd rows shifted by half a cell in X (the
  same layout as the 400-unit combat grid, WU-25). A cell's point is its centre at the craft
  type's `Layer_Z_Adjust` height. A cell holds at most one squadron, of any side: a squadron can
  take a cell only when nothing occupies it.
- **WSQ-09** (debug build, EWSQ-13, EWSQ-24, EWSQ-25) When a squadron reverts to idle (the end of a
  move, the end of combat, WSQ-11, WSQ-14) it claims an idle cell for its hold point:
  - a squadron that already holds a cell keeps it;
  - else it takes the cell under its desired position when that cell is free;
  - else it searches rings around that cell (the ring's border cells, and the start cell, row by
    row from the low corner), examining at most 64 cells in all. A candidate is a cell with no
    squadron in it. Each ring's candidates are scored by the squared distance from the cell point
    to the desired position; the first strictly lowest wins. A ring without a candidate widens the
    search; after 64 cells without one the squadron claims nothing and keeps its desired position;
  - the claimed cell's point becomes the desired position of the container and of every craft.
  So two squadrons that go idle at one point (two escorts of one carrier, two squadrons ending the
  same move) hold two different cells at least 120 units apart; they never stack.
- **WSQ-10** (debug build, EWSQ-08) *Moving.* The craft is out of combat (WSQ-04).
  - Without a path, it flies on along its velocity.
  - The leader advances every member's path segment once it is past the current segment's half
    plane. At the path's end, unless the craft is in directed combat, every member's desired
    position becomes the path's last point at the `Layer_Z_Adjust` height, its desired facing the
    leader's, and every member reverts to idle (WSQ-11, which claims the idle cell, WSQ-09).
  - Otherwise every craft forms up (WSQ-17) at the `Layer_Z_Adjust` height at its current maximum
    speed (WSQ-12), or at the formation's speed when the formation sets one (movement walk).
- **WSQ-11** (debug build, EWSQ-13) *Revert to idle* gives up the squadron's idle cell, clears the
  player's direct move and attack flags, sets the state idle, ends combat (WSQ-21), clears the
  craft's paths and claims an idle cell (WSQ-09).
- **WSQ-12** (debug build, EWSQ-09) A craft's current maximum speed is its type's `Max_Speed`
  (times `Object_Max_Speed_Multiplier_Space`, FM-01), except on an escort move with a target: then
  it is the formation's override maximum speed. Its current minimum speed is `Min_Speed`, on such an
  escort the lesser of that and half the override. How the formation sets the override belongs to
  the movement walk.

### Directed combat

- **WSQ-13** (debug build, EWSQ-10) *Directed combat.* The craft's out-of-combat defense is 0
  (DG-26). The target is the squadron's formation's attack target (with a hardpoint when it names
  one); when there is none, or it is being deleted, the squadron attacks the first enemy squadron
  joined in its combat cell (FD-09).
- **WSQ-14** (debug build, EWSQ-10) With no target, or a target the craft's owner cannot see
  (fogged):
  - a craft still on an unfinished path keeps moving (WSQ-10);
  - otherwise the leader clears the player's direct attack flag, sets every member's desired
    position to its own position plus one frame of its velocity at the `Layer_Z_Adjust` height,
    and reverts every member to idle (WSQ-11: each claims the idle cell nearest that point);
  - a follower does nothing else that frame: it flies on along its velocity. (FD-09 is the
    leader's part.)
  - after that the formation's own order counts: with the target a diversion, the formation plans
    the way back to the destination under it (movement walk WMV-15, FD-09).
- **WSQ-15** (debug build, EWSQ-10) The squadron fights at close range when it records the same
  combat cell as its target, or when its leader is within the strafe reach of the target:
  `Strafe_Distance` plus the target's soft radius, in the plane (to the hardpoint's position when
  the target names one). At close range the leader clears every member's and the container's
  paths; a target that is a squadron starts the dogfight (WSQ-19), anything else gives up the
  combat cell and runs WSQ-18.
  The formation retains its destination attachment separately from the shared team order.
  An ordinary attack fills an absent attachment through OR-24; a destroyed attachment is
  replaced by the same selection. Formations sharing a command coordinator and active target
  share the first member's choice; independent orders remain separate. The remake replaces
  on the next flight frame; the original coordinator-phase cadence remains the documented
  seam in [space fighters](../space-fighters.md#attack-runs). Approach planning and WSQ-18 use that world position too
  (debug build, distant-station evidence EDSH-01 to EDSH-08).
- **WSQ-16** (debug build, EWSQ-10; FA-07) Beyond the strafe reach the squadron gives up its combat
  cell; a craft on an unfinished path flies the approach as a move (WSQ-10: out of combat, in
  formation, at the layer height); otherwise it steers around ships (WSQ-35) or heads straight
  for the target at its current maximum speed (FA-01).
- **WSQ-17** (debug build, EWSQ-06, EWSQ-07; FM-11, FM-12, FM-13) *Form up* at a speed `p` and a
  height `h`:
  - the wanted speed is the formation speed (WSQ-18a) between 0.5 `p` and 1.5 `p`; when it exceeds
    `Max_Speed`, the frame's turn, thrust and lift budgets are all scaled up by wanted over
    `Max_Speed`;
  - the aim point: the leader on a path looks along its path's current segment, a turn radius
    ahead (360 / `Max_Rate_Of_Turn` x speed / 2 pi, with the speed the greater of the wanted
    speed and the craft's own), plus the formation's Y-offset coefficient times the segment's left
    normal (FO-10); this applies on a single-squadron move as well. Followers use the leader's
    velocity, rather than their own path segment. Otherwise the aim is the leader's position plus a turn radius along the
    leader's velocity (its facing when it stands still);
  - the aim's height eases toward `h`: when the craft is closer to the aim in the plane than the
    distance it needs to level out (|pitch| / `Max_Lift` x speed), the height is interpolated by
    that share; then the craft's slot less the leader's (WSQ-51) is added;
  - it steers around ships (WSQ-35) or heads for the aim (WSQ-25).
- **WSQ-18a** (debug build, EWSQ-05; FM-12) *Formation speed* for a follower, from a wanted speed
  `w` and bounds `slow` and `fast`: only when the squadron's formation error (WSQ-52) exceeds
  `Squadron_Formation_Error_Tolerance` in size, and only by the craft's own error `e` along the
  leader's velocity (its offset from its slot).
  The squadron error is the largest absolute slot error projected onto the
  leader's facing, including pitch; the individual correction below instead
  projects onto its velocity. The gate stays closed at the tolerance itself:
  - `e` above the tolerance (ahead): the speed blends from the leader's speed toward `slow` by
    `e` over the distance to slow from `w` (clamped to 0..1);
  - `e` below minus the tolerance (behind): it blends toward `fast` by -`e` over the braking
    distance from the greater of `fast` and the craft's current speed down to `w`, bounded only
    below by 0, so a far-behind follower is asked for more than `fast`;
  - otherwise, and always for the leader, the speed is `w`.
  Nothing caps the result (WSQ-37). The braking distance grows with the craft's own speed, so the
  asked speed falls as the craft speeds up: with `Max_Thrust` 1 (the FoC craft), a follower
  2000 units behind a leader at 3.6 settles near 19 units a frame, 20 000 behind near 42.
- **WSQ-18** (debug build, EWSQ-11; FA-01 to FA-04, FS-04) *Against a ship* (any target that is
  not a squadron). The leader, beyond the strafe reach (in the plane), heads for the
  target at its formation speed between `Min_Speed` and 1.5 `Max_Speed` (for the leader that is
  `Max_Speed`), steering around ships; within it, while the target lies inside 45 degrees of yaw
  and pitch of its nose and within the reach in 3D, it keeps heading for the target. Otherwise, and for every follower, the
  craft forms up (WSQ-17) at `Max_Speed` at the target's height. **A lone craft target (not in a
  squadron) is a ship here**: FoC gives it the same runs.
- **WSQ-19** (debug build, EWSQ-12; FD-01 to FD-08) *Dogfight against a squadron.* As FD-02 to
  FD-08 say; in brief:
  - while the target squadron records no combat cell, the squadron records the WU-25a cell
    without joining it; its leader heads for the target at its actual maximum speed, the others
    form up at `Max_Speed` at the target's height;
  - once the target records a cell the squadron joins it; a craft farther than 400 / sqrt(2) from
    the cell point in the plane flies back (the leader to the cell point, the others form up at
    the layer height);
  - within that reach: retaliation (FD-04), then a running chase is followed (WSQ-33) or, when
    the chased craft cannot be followed, headed for at the current maximum speed with avoidance;
    a craft with no chase and a run-out timer pairs (FD-06); a craft with no chase and a running
    timer (a chased craft) flies as outside the reach.
  - **The dogfight's leash is the cell's reach**: a chaser follows its chased craft only while the
    chaser itself is within 400 / sqrt(2) of the cell point; past it, it turns back. A chase has
    no other distance limit.
- **WSQ-20** (debug build, EWSQ-16) *Pairing when a target is acquired.* When a squadron craft's
  targeting hands its squadron a squadron target while the squadron's formation still attacks
  something else, the team locomotor notifies every member. A member whose chase timer has run
  out immediately chases the first craft of the target squadron (roster order) whose own timer has
  run out, without the follow test (FD-05); both timers restart at ten seconds and the chased
  craft drops its own chase (FD-06's bookkeeping). Only a craft with a team is notified, and only of
  a target that has a team: a craft without a team (WSQ-05) neither pairs this way nor is paired with
  (debug build: the notification tests the craft's team membership and the target's team behaviour
  first; space-fighters FA-06). So a squadron that turns on another squadron
  can pair its craft with the enemy's before it reaches the cell. The space targeting service
  compares the held target and hardpoint to the formation's attack target and hardpoint. The
  team setter passes its player-direct flag as both the direct and pursuit flags. An autonomous
  mismatch notifies the team locomotor; a player pursuit outside attack reach instead asks the
  movement coordinator for an attack destination (WSQ-46).
- **WSQ-21** (debug build, EWSQ-13) *End of combat*: the squadron clears the player's direct
  attack flag and its attack target, and gives up its combat cell. A craft outside a squadron
  clears its own target.
- **WSQ-22** (debug build, EWSQ-14; FD-09) A dead target is replaced by the first live enemy
  object joined in the squadron's combat cell: the squadron is ordered to attack it (not as a
  player order).

### Flight (heading, turn, pitch, speed, move)

FM-27's zero yaw is verified for a direction between points with coincident planar
coordinates. Applying it when reading back a vertical rotation is an inference from that
conversion; the retail rotation read-back remains unverified.

- **WSQ-23** (debug build; FM-02) A heading toward a point: the point in the craft's frame
  (unyawed, then unpitched), its yaw and pitch clamped to [-180, 180).
- **WSQ-24** (debug build, EWSQ-15; FM-06) Flip upkeep at the start of every service: a pitch past
  90 degrees re-expresses the facing turned about (yaw and roll plus 180, pitch mirrored less one
  `Max_Lift` step).
- **WSQ-25** (debug build, EWSQ-04; FM-02 to FM-05) *Head for a point* at a speed: nothing happens
  when the frame's turn or thrust budget is used up. A craft with less than 90 degrees of yaw to
  go stops flipping. The yaw step (WSQ-27), then the pitch step (WSQ-28), then the speed step
  (WSQ-29).
- **WSQ-26** (debug build, EWSQ-04; FM-06) A craft not idle that wants to turn more than 170
  degrees, and has lift, loops instead: yaw 0, pitch toward 180 degrees up (down when the point
  lies below the nose), and keeps looping until it is within 90 degrees of yaw.
- **WSQ-27** (debug build; FM-03) The yaw step banks into the turn up to `Bank_Turn_Angle` at
  `Max_Rate_Of_Roll` times the unused turn share, and yaws by at most `Max_Rate_Of_Turn`, not while
  still leaning the other way. The roll-unroll equivalence has no effect (G-F9).
- **WSQ-28** (debug build; FM-04) The pitch step: at most `Max_Lift` a frame.
- **WSQ-29** (debug build, EWSQ-04; FM-05, FM-07) The speed step: the speed (the length of the
  current velocity) moves toward the wanted speed by at most the frame's thrust budget; the
  velocity becomes that speed along the new facing, pitch included. There is no clamp to
  `Max_Speed` or any bound.
- **WSQ-30** (debug build; FM-01) Every flight tag above is the type's value, and the speeds, turn,
  lift and roll rates are scaled by `Object_Max_Speed_Multiplier_Space` (1.2, data).

### Following, avoidance and stops

- **WSQ-31** (debug build, E457-02) The follow test (FD-05): within `Targeting_Max_Attack_Distance`
  (3D) and 90 degrees of yaw and pitch of the nose.
- **WSQ-32** (debug build, E457-04) Chase timers are ten seconds (300 frames); run out at start plus
  count.
- **WSQ-33** (debug build, EWSQ-29) Following: turn and pitch toward the chased craft; speed toward
  the chased craft's current speed, or the craft's own current minimum speed within
  `Minimum_Follow_Distance` (data: X-wing 25, TIE fighter, TIE bomber and Y-wing 50). No
  avoidance, no loop. Unclamped: a chaser matches whatever its target flies.
- **WSQ-34** (debug build, EWSQ-17) A chased craft that leaves the game (dies, is removed) clears
  the chaser's chase; the chaser's timer runs on (FD-08).
- **WSQ-35** (debug build, E457-07; FD-10) Avoidance of ships and static objects (not asteroid
  fields, ion storms or nebulae) while idling, forming up, closing, on a run and heading for a
  chased craft it cannot follow; then 15 frames straight on. The narrow phase uses an explicit
  transformed model box when supplied, otherwise eligible model surfaces (FD-10,
  E6234-FD01). Only the explicit box reports a contained start; the mesh path reports surface
  contacts without inferring volume containment from either its bounds or a broad sphere.
- **WSQ-36** (debug build, E457-08; FD-11) Craft never avoid each other.
- **WSQ-37** (debug build, EWSQ-04 to EWSQ-06) *Speeds while fighting.* No service clamps a
  craft's speed. The asked speed exceeds `Max_Speed` only through the formation speed of a
  far-behind follower (WSQ-18a, self-limiting), the idle speed of a far follower (WSQ-06), a
  chaser matching a fast target (WSQ-33) and the escort override (WSQ-12); the speed then changes
  by at most the thrust budget a frame, and form-up scales that budget by the same ratio (WSQ-17).
- **WSQ-38** (debug build, EWSQ-17) *Dead stop* (an emergency stop: abilities and scripts, not the
  player's stop): out of combat; while the squadron's formation error exceeds the tolerance, or
  its bounds' diagonal half-length exceeds 1.33 times its formation radius, the leader flies at
  its minimum speed toward a point two frames of that speed ahead along its desired facing, and
  the others form up at their minimum speed at the layer height; otherwise each craft turns to its desired facing and
  brakes to 0. No M2 order causes it.
- **WSQ-39** (debug build, EWSQ-17; FO-03) *Stop* (the player's stop): the craft goes idle, drops
  its paths, and holds its container's position. It claims no idle cell until its next revert to
  idle.
- **WSQ-40** (debug build, EWSQ-18; FM-08) Every service ends by moving the craft by its velocity.
  The height correction toward terrain and water runs only in land mode: in space a craft changes
  height only by pitching.

### The craft's targeting service (every frame) — interface only

- **WSQ-41** (debug build, EWSQ-26; E1192-WSQ41-a..d) A squadron craft adopts its formation's attack target (and
  hardpoint) as its own and its weapons', when that target passes base admission and is in reach. This query
  starts at the base destination (stack index 0), not the current top override. An autonomous
  attack override above an idle/escort base does not qualify; the separate collision-target
  fallback can still supply an enemy. Held-target suitability and notification use the top
  destination instead (WSQ-45/46). The base query accepts a hostile object destination unless
  its native destination movement type is escort; an object attack-move is included, as well as an explicit
  attack. The remake represents object attack-move with escort mode plus attack-move diversion:
  the retained diversion distinguishes it from guard, including after a face-only order.
  Adoption marks the target direct before the autonomous scan, so a nearby higher
  priority fighter does not replace that destination. A point, friendly object or guard does
  not supply this hostile non-escort base. Scan priority and its exclusions do not veto direct
  formation adoption. The following subrules distinguish entry from retention and release:
  **WSQ-41a** Base admission checks hostility, life, limbo and the special-weapon/starbase
  exception; non-team objects also need living projectile collision and valid-target flags.
  It does not check fog visibility, stealth targetability, weapon category compatibility or
  scan priority. **WSQ-41b** With no selected hardpoint, adoption tests the target centre plus its
  facing hard extent; an explicitly selected standing hardpoint supplies its own point and
  the soft radius (AT-10). A nearer hardpoint chosen later for firing cannot enlarge this
  admission. Minimum reach also gates adoption; refusal does not require the subsequent ordinary
  target service to choose a different object. **WSQ-41c** The subsequent held-target service clears a dead, missing, fogged or
  uncountered stealthed target and returns before scanning; it does not reset the scan clock.
  While a retained hidden base stays eligible and in reach, adoption repeats followed by this
  clear/return: no autonomous scan runs, even after its deadline expires. Removing that base
  or moving it outside entry reach lets an already-due ordinary scan run; revealing it instead
  retains the newly visible direct target without scanning. **WSQ-41d** A visible direct target remains held
  despite weapon-category refusal, lower scan priority or later range loss. Those are not
  autonomous rescan triggers. Death, visibility loss or replacement of the underlying base
  clears the member's holder; a face-only order preserves that base. An ordinary admitted scan after release
  still observes its existing deadline. Regression cases cover retained hidden bases and
  unattackable targets beyond the ordinary deadline, replacement and eventual alternative
  acquisition, explicit attack replacement, stop and move replacement through arrival, asserting
  equal hashes on 1/2/4/8 workers. A pending buzz request preserves the ordinary team target
  and base (FS-23), while its plain Move clears craft weapon targets through FT-07. Application
  Stop removes that base and permits ordinary autonomous acquisition.
- **WSQ-42** (debug build, EWSQ-27; FT-02, FT-06, G-F5) Without a target the craft scans for one
  itself, around itself, at most once per scan period: each scan sets the next one 30 frames plus
  a synchronized random 0 to 15 frames later. The scan range is the craft's
  `Targeting_Max_Attack_Distance` plus the divert allowance its squadron's formation grants (the
  chase range of the formation's order: `Idle_Chase_Range`, `Guard_Chase_Range`,
  `Attack_Move_Response_Range`; the movement walk owns which applies). Players are tried from a
  random start; a priority-1 find ends the scan (space-targeting).
- **WSQ-43** (debug build, EWSQ-26) What a squadron craft's scan finds goes to the squadron, not
  the craft: the squadron takes it as its attack target (WSQ-47) and every member takes it.
  Only a craft that holds no target shares: a craft holding one that finds a better target takes it
  alone (WSQ-45) and notifies (WSQ-46); the team and its other members keep theirs.
  The remake partitions this work by squadron, visits its members in ascending-ID service order,
  and stops after the first share. Sparse results commit in global ascending-ID order, including
  target loss; unused later scans neither run nor advance their clocks.
- **WSQ-44** (debug build, EWSQ-26) A held target is dropped (the craft clears it) when it is in
  limbo, dead, being deleted, stealthed and the craft cannot target stealth, or fogged for the
  craft's owner. When the craft held the team's target, the loss is shared in the same ordered
  commit: the team drops its target, hardpoint and approach and leaves its cell, every member
  holding that target lets go, and the formation's attack destination is cleared as an unmatched
  find would (a member's different target is kept by the loss itself; the ended combat then sets
  the team's target to none, which clears it, WSQ-47).
- **WSQ-45** (debug build, EWSQ-26; G-F5) A held target that is unsuitable, or whose priority is
  not the best (1), is re-scanned for a better one on the scan period; a better find replaces it.
  Candidate admission accepts the exact held formation target, the craft's own attack reach, or
  formation diversion from its destination. The two distance tests include the target's hard
  X extent when the absolute cosine of its planar facing to the sight line exceeds 0.7071,
  otherwise its hard Y extent (debug build, AT-10). These extents use the canonical footprint,
  including authored custom overrides (AV-05), or the loaded collision half extents when there
  is no layered footprint. Member admission applies this expansion;
  ordinary ship targeting and formation adoption retain their separate extent gap.
- **WSQ-46** (debug build, EWSQ-26) When a craft's target is not yet its formation's attack
  target, a non-player target notifies the team locomotor (WSQ-20). A player-directed pursuit
  outside attack reach asks the movement coordinator for an attack move of its formation toward
  the target's squadron (the FA-07 approach path); the team setter supplies its player-direct
  flag as both direct and pursuit. Movement walk owns the resulting destination.

### The team service (the container, every frame)

- **WSQ-60** (debug build, EWSQ-60..62; data; Y-wing recording) The spawned team container
  starts with its own type's `Tactical_Health`, whose default is 100, multiplied by
  `Object_Max_Health_Multiplier_Space` (stock 1.5). The hull getter returns this object-local
  value, not the sum of craft health. All five M2 squadron container types omit the health
  tag, so their initial hull is 150. They author no `Shield_Points` (default zero); their craft's shields
  are separate. The trace loads the resolved `Create_Team_Type` (default `Team`), including
  inherited overrides, and reports its hull independently of the live roster. This reporting
  metadata does not change the craft's damage pools or the last-craft death rule (WSQ-57).

- **WSQ-47** (debug build, EWSQ-22) Setting the squadron's attack target: a craft of a squadron
  stands for its squadron; the squadron signals a move start; every member's targeting and every
  weapon hardpoint of every member takes the target (FT-05, FO-04). Setting it to none does the
  same: a new order whose formation has no attack target, the end of a combat without a target
  and the end of a move each set the team's target to none, and every member is left without
  one. This clears a player-given target too (the craft's target is cleared without its lock;
  only an ability's forced target survives). The remake applies it at the start of each targeting
  step: a squadron that holds no target leaves no member holding one, so a member takes a target
  again only by a fresh scan (WSQ-43). Weapon targets follow the craft's target as in the
  share. A team target removed with its object, with no setter run, is the WSQ-44 loss.
  Timing: the debug build clears in the craft's next locomotor service after the order, not at
  the order itself; the remake clears at the next frame's targeting, since orders apply after a
  frame's targeting. No shot falls in between (shots launch after targeting in each frame) and
  flight follows the formation's destination, which the order has already cleared; only the
  order frame's snapshot still shows each craft's old target.
- **WSQ-64** (debug build, ER2866-01/02; WSQ-20, WSQ-47) Sharing or replacing a live squadron
  attack target updates targeting and acquisition pairing without changing an idle craft's
  desired hold point. A craft holding the team's live target that finds a better one takes it
  alone (WSQ-43); its notification can move the formation's destination to it (WDF-03) while the
  team keeps its target, and the hold point stays. It does not revert the craft to idle. Movement notification can separately
  adopt a formation attack destination under WDF-03; genuine idle reversion still follows
  WSQ-11/14. In particular, an idle craft without a movement formation keeps its hold point
  when its retained shared target changes. Recentring it at its current position is not part
  of the target setter or the acquisition notification.
- **WSQ-65** (debug build, EWSQ-22/26; WCC-18; S-45 retail comparison) A craft's own find (not a
  player's order) reaches the squadron together with the target's best hardpoint as that craft
  sees it (WCC-18: the craft's priority set, then the hardpoint nearest the craft). The squadron
  hands the target and that hardpoint to every member and to every weapon hardpoint of every
  member (WSQ-47). Each craft holds the hardpoint and its weapons fire at it, and only at it, while
  it stands (as OR-25 for an ordered one). A player-direct share keeps the order's hardpoint, or
  none. Ships are not covered: their hand-off is WCC-17, still open (capital-combat G-2).
  Measured on S-45 (40 seeds, the Acclamator's bombers and fighters against a held Nebulon-B): the
  shield empties at a median of tick 1108.5 (1012 to 1208), all 40 inside the ±15 % window,
  against 1206.5 (1012 to 1466, 7 of 40 late) before; retail 1032 and 1122. The near-side BL
  falls at a median of 409.5 (1130 before; retail 287 and 428). The hull falls at a median of 1564
  (1594 before; retail 1522 and 1564). Before, the bombers' first run split over FL and BL and
  their second put every torpedo into BR. Now each run goes to one held hardpoint.
  Retail still kills the far-side BR and FR in both recordings; ours kills BR in 11 of 40 seeds
  and FR in 29 (tests/fidelity/README.md, time to kill).
- **WSQ-66** (debug build, the hand-off WCC-17 describes) When a craft holds no hardpoint for its
  target, or the one it holds is destroyed, and its squadron flies in a movement formation, the
  craft takes the formation's attachment on that target while it stands, else the target's best
  hardpoint as the craft sees it, and holds that one (WSQ-65). A craft whose squadron has no
  movement formation picks nothing; its hardpoint weapons go back to the nearest hardpoint per
  shot (space-weapon-fire W-05).
- **WSQ-48** (debug build, EWSQ-19) The container's bounds are the union of its craft's model
  bounds; its position is their centre (unless its team locomotor holds it; hyperspace only), and
  its selection box scale twice the larger planar extent.
- **WSQ-49** (debug build, EWSQ-24) Giving up a cell (idle or combat) removes the squadron from the
  cell's list and clears its recorded cell.
- **WSQ-50** (debug build, EWSQ-19) A squadron holding an idle cell has its container placed on the
  cell's point every frame; a squadron in neither grid points its icon at its formation's centre.
- **WSQ-51** (debug build, EWSQ-20, EWSQ-21; FM-10, FM-14) *Slots.* The leader is the first craft
  of the roster. Slot k belongs to the k-th craft **of the current roster**: when a craft dies it
  leaves the roster and every craft behind it moves up one slot (the leader's death makes the next
  craft the leader and slot 0 its slot). A slot is the `Squadron_Offsets` row less the mean of the
  first n rows (n the live craft; the mean is kept by a running update that subtracts the wrong
  row on a removal, which has no visible effect since only slot differences are used), turned by
  the leader's facing (yaw, then pitch, then roll) every frame.
- **WSQ-52** (debug build, EWSQ-20) *Formation error*, every frame: for each craft after the leader,
  its offset from the leader plus the leader's slot less its own, along the leader's facing
  (forward axis); the squadron's error is the signed value of the largest in size. WSQ-18a gates
  on it.
- **WSQ-53** (debug build, EWSQ-19) The container's facing is the leader's.
- **WSQ-54** (debug build, EWSQ-28) The team locomotor copies its leader's state (idle, moving,
  directed combat) into the container, advances the container's path with the leader's, and drops
  the container's path when no member has one.

### Launch, recovery and losses

- **WSQ-55** (FL-01 to FL-11) The spawner's rules stand as documented.
- **WSQ-56** (debug build, EWSQ-21) Adding a craft to a squadron puts it last in the roster; the
  first craft added leads.
- **WSQ-57** (debug build, EWSQ-21; FC-01) Removing a craft (death): it leaves the roster at once
  (WSQ-51); the squadron's container is destroyed with its last craft, which releases the spawner
  entry (FL-08). The killed craft's dead copy spins away or explodes (space-fighter-deaths).
- **WSQ-58** (debug build, EWSQ-17, EWSQ-63..68) A newly created craft is idle and holds its
  container's position, or its own position without a parent. This is retained desired-position
  state, not a fresh read of the container's changing world position. The craft initializer
  claims no idle cell; ordinary idle reversion claims one under WSQ-09, while the separate
  assembly mode below can claim one during creation.
  - The ordinary skirmish company path creates and places the craft before creating their
    team. They have no parent at initialization, so each retains its own placed point. Team
    attachment sets membership and formation bookkeeping without replacing that point.
    This assembly path does not request the separate idle-cell placement mode; a creation
    path which does request it explicitly sets each member's hold to the claimed cell.
    These are distinct producers, not a rule that all newly parented craft recenter their hold.
  - Ordinary position publication updates position and transform without replacing the
    retained locomotion destination. A later position sample alone therefore cannot recover
    that destination.
  - Lua `Teleport` is a separate producer. On a team it preserves each member's offset from
    the container and teleports every member. The locomotion path writes each teleported
    object's desired position from its resulting world position and clears its idle/combat
    cell coordinates. Space placement also applies that object's `Layer_Z_Adjust`.
    The member's degenerate-movement follow-up excludes members of a team; it does not
    replace their destination with the container's.
    Ours (TL-13): the squadron stops on teleport, its hold is the leader's own new point, its
    formation base the container's, and it gives up the idle and combat cells it held.
    Queued move legs are dropped, as by an ordinary Stop. A lone fighter, its own container
    (WHE-SQ-02), lands on the point once.
  - Lua `Face_Immediate` calls immediate facing. Its inspected space entry changes facing
    without writing desired position; the separate land position-adjustment branch does not
    apply. WSQ-06 consequently reads the leader's retained post-teleport destination.
  - The S-97 recorder stages its single team wrapper with `Teleport` followed by
    `Face_Immediate`. Replacing only recorded craft poses leaves out this destination producer.
    Each staged leader's retained destination is therefore its own teleported position at
    sample zero (S-97 capture: every leader's desired point is its spawn point), which differs
    from the container's point a slot away. Ordinary skirmish placement reaches the same
    leader-point hold through the unparented initialization above; the container's point
    stays the formation base (FM-20). A hangar launch does not go through this producer and keeps
    its bay or spawner point. A later recording boundary, such as S-98's native frame 150,
    needs the retained destination at that boundary; its current pose alone does not
    establish that value.
- **WSQ-59** (debug build, EWSQ-17) A move order given to one craft is refused (the squadron's
  container takes orders, FO-01).

## The existing rules against this walk

| Existing rule | Verdict |
| --- | --- |
| FL-01 to FL-11 | same (spawner side, not re-read) |
| FM-01 | same (WSQ-30) |
| FM-02, FM-03, FM-04, FM-05, FM-07 | same (WSQ-23, WSQ-25, WSQ-27 to WSQ-29) |
| FM-06 | same (WSQ-24, WSQ-26) |
| FM-08 | same (WSQ-40) |
| FM-10 | same: slots follow the current roster index, so craft move up a slot when one ahead dies (WSQ-51) |
| FM-11, FM-13 | same (WSQ-17); FM-11 omits the budget scaling, which FM-13 states |
| FM-12 | same formula; **differs** in the gate: FoC gates on the squadron's largest formation error along the leader's facing (WSQ-52), FM-12's text says "the squadron's error" but the remake gates on the craft's own |
| FM-14 | same (WSQ-51) |
| FM-20 | same (WSQ-06); **missing there**: the hold point is the squadron's idle cell (WSQ-08, WSQ-09) |
| FM-21 | **differs**: FoC's escort is a formation move toward the escorted unit (WSQ-10, WSQ-12; movement walk) that ends in an idle cell; FM-21 holds the carrier's exact position |
| FA-01 to FA-05, FA-07 | same (WSQ-15, WSQ-16, WSQ-18) |
| FA-06 | same: a craft without a team gets ship runs (WSQ-18), never a chase or a dogfight |
| FD-01 to FD-08, FD-10, FD-11 | same (WSQ-15, WSQ-19, WSQ-31 to WSQ-36); **missing there**: the pairing at target acquisition (WSQ-20) |
| FD-09 | same, plus the idle cell claim at the end (WSQ-14) |
| FD-12, FD-13 | recording-based, not re-read |
| FT-01 | **differs**: FoC also drops a target that is in limbo or stealthed (WSQ-44) and re-scans an unsuitable or not-best one (WSQ-45) |
| FT-02, FT-03 | **differs**: each craft scans around itself on a 30-to-45-frame period (WSQ-42, WSQ-43); FT-02 scans once a second for the squadron from its hold point |
| FT-04 | same result (recording) |
| FT-05, FT-07 | same (WSQ-43, WSQ-47, WSQ-65) |
| FT-06 | explained: the first scan comes 30 + 0..15 frames after the launch (WSQ-42), which covers the recordings' 30 to 35 (G-F5) |
| FC-01 | same (WSQ-57) |
| FC-02 | not settled tick-zero placement, free-space starting placements (legacy EAWR-597) |
| FO-01, FO-02 | same (WSQ-10, WSQ-59) |
| FO-03 | same (WSQ-39) |
| FO-04 to FO-09 | not re-read (orders and group moves: movement walk) |
| SP-01 to SP-09 | not re-read (space-fighter-deaths) |
| WU-25, WU-25a | same (WSQ-08 shares the layout) |

## Gaps against the remake

Our code: `src/sim/tactical/fighters_motion.cpp` and `src/sim/tactical/fighters_targeting.cpp` (the locomotor class and the squadron target scan) and
`src/sim/tactical/session_types.hpp` (the squadron frame) and
`src/sim/tactical/session_step.cpp` (the dogfight and chase phases, the container update).

| Rules | Ours | Verdict |
| --- | --- | --- |
| WSQ-01 to WSQ-03 | `Locomotor::run`: the mode is chosen per squadron (attacking, moving, idle) | same in effect; the dead-stop state is missing (not needed in M2) |
| WSQ-04 | `CraftStep` out-of-combat defense | same |
| WSQ-05 | tests/replay/fighter_spawner_tests.cpp test_teamless_idle; tests/replay/dogfight_order_tests.cpp test_teamless_idle_off_map | implemented (legacy EAWR-8117) |
| WSQ-06, WSQ-07 | `Locomotor::idle` | same |
| **WSQ-08, WSQ-09, WSQ-50** | none: an idle squadron holds `SquadronState::anchor`, the exact point it was given | **missing** (overlapping squadron craft (legacy EAWR-674): escorts of one carrier and squadrons ending one move stack) |
| WSQ-10, WSQ-11 | `Locomotor::move`, `squadron_move_arrived` | same, except the idle cell claim (WSQ-09) |
| WSQ-12 | none: the escort flies at `Max_Speed` | differs (escort override speed; movement walk) |
| WSQ-13 to WSQ-17 | `Locomotor::directed_combat`, `form_up`; the strafe reach adds the target's soft radius from the combat geometry (WWP-21: ordinary space craft and team containers use the type radius; ideal geometry requires a specialized formation-team locomotor) | same |
| WSQ-18a | `Locomotor::target_speed` | **differs**: gated on the craft's own error, not the squadron's largest (WSQ-52) |
| WSQ-18 | `directed_combat` with `target_craft` | same: `target_craft` only for a team target, a craft without a team gets the runs (FA-06) |
| WSQ-19, WSQ-22 | `dogfight`, the session's dogfight and chase phases | same |
| WSQ-20 | partitioned pairing candidates in `Tick::targets`, sparse roster-order commit | acquisition pairing before cell reach/follow tests |
| WSQ-21 | FD-09 in the session | same |
| WSQ-23 to WSQ-30 | `head_for`, `adjust_turn`, `adjust_pitch`, `adjust_speed`, `handle_flip` | same |
| WSQ-31 to WSQ-36 | `followable`, `follow`, `avoid` | same |
| WSQ-37 | no clamp, formulas match | same; the soak's 40x to 1974x runaways are **not** explained by any FoC rule: something else in ours (see the gap note below) |
| WSQ-38 | none | missing, not needed in M2 |
| WSQ-39 | FO-03 | same |
| WSQ-40 | FM-08 | same |
| WSQ-41a..d | partitioned base adoption before member scans; retained-base replacement clears member direct state | object attack-move and explicit attack adopt inside centre/extent reach; fog clears and returns, visible direct holders retain outside reach or weapon compatibility; idle/guard overrides remain autonomous; destination-stack collision fallback and complete hardpoint-stack persistence remain gaps |
| WSQ-43, WSQ-47 | `Tick::targets` member results and `hand_target` | normalized team sharing with the actual player-direct flag |
| WSQ-65, WSQ-66 | `commit_squadron_target` shares the finder's `best_hardpoint`; the weapon service keeps a squadron craft's standing hardpoint, re-picks it in a formation and aims only at it | same |
| WSQ-42 | `target_combat` in partitioned member preparation | per-member collection box, own 30 + 0..15 clock and formation diversion admission; guard candidates admit from the guarded destination; launch admission delay retained |
| WSQ-44, WSQ-45 | `UnitCombat::ship_target`, shared target-loss commit | live/hostile/visible checks, member admission with facing-dependent hard extent, and better-target rescan; `commit_squadron_target` shares a held target's loss with the team, its members and the formation destination, then ends the combat; stealth and detailed limbo service remain outside this port |
| WSQ-46 | separate shared team target and active formation destination; sparse per-frame mismatch notification | WMV-17 allowance-circle admission of a non-player find always runs and gates only movement diversion (WDF-03); a player's attack sets the destination and starts the FA-07 approach without splitting the base destination (WMV-18); initial sharing and WSQ-20 roster pairing survive refusal; WDF-02 retains targets without a formation and otherwise checks the active destination |
| WSQ-48 | container at the centre of its craft's positions | same (points, not model bounds: negligible) |
| WSQ-53 | the squadron phase gives the container its leader's rotation and placement every frame | same |
| **WSQ-51** | `roster_offset`: the surviving roster | current roster order closes the slots after a death (FM-10) |
| WSQ-52 | none | missing (part of the WSQ-18a gap) |
| WSQ-54, WSQ-56 to WSQ-57 | squadron frame, FC-01 | same |
| WSQ-58 | `bind_squadrons` initializes the hold of a squadron placed at the start from its leader's point (the staged teleport's destination; the container's point stays the formation base), `launch` from the bay or spawner point | hangar creation matches; placed squadrons match the teleported-leader destination at S-97 sample zero (`test_placed_idle_hold`); a scripted teleport resets the hold to the leader's landing point (`test_script_teleport_squadron_hold`); recorded pose replacement alone does not restore retained hold |
| WSQ-59 | a move given to one craft is accepted, ends the team's ion shot and Hunt (abilities WAB-40, WAB-51) and changes nothing on the craft | same; an attack given to one craft still gives it its own target (not traced, fidelity list) |

**The runaway note (dogfight craft dispersion, scatter and burst timing, and long-battle soak).** FoC's speed rules (WSQ-37) let a follower fly
several times `Max_Speed` while it catches up, never 40 times: the asked speed falls as the craft
speeds up (WSQ-18a) and the idle ratio falls as it closes (WSQ-06). Ours uses the same formulas, so
a craft at 40x to 1974x of its maximum speed, 160 000 units off the grid, comes from something
FoC does not do: a bogus hold or slot point far away, a position set, or a Q24 edge. The retail dogfight outcome comparison
worker owns that bug (dogfight craft dispersion, dogfight scatter and burst timing); this walk files no duplicate.

### XML tags this subsystem reads

`Squadron_Units`, `Squadron_Offsets`, `Squadron_Formation_Error_Tolerance` (data: 25, one 35),
`Max_Speed`, `Min_Speed`, `Max_Thrust` (data: 1.0 on the FoC craft), `Max_Rate_Of_Turn`,
`Max_Lift`, `Max_Rate_Of_Roll`, `Bank_Turn_Angle`, `Strafe_Distance`, `Minimum_Follow_Distance`,
`Layer_Z_Adjust`, `Out_Of_Combat_Defense_Adjust`, `Targeting_Max_Attack_Distance`,
`Targeting_Priority_Set`, `Idle_Chase_Range` (data: 200 on most containers), `Guard_Chase_Range`
(1000), `Attack_Move_Response_Range`, `Autonomous_Move_Extension_Vs_Attacker`,
`Can_Fighter_Fire_When_Idle`, GameConstants `Object_Max_Speed_Multiplier_Space` (1.2) and
`SpaceIdleMovementSpeed` (0.0 in the FoC data, WSQ-05). The spawner's tags are FL-01's.

The [fighter and AI coverage audit](../tag-coverage-fighters-ai.md) qualifies
`Container/Squadron_Formation_Error_Tolerance` and `Container/Squadron_Offsets` as
`deferred` for hero-team dispatch (TCFA-04), rather than stale applied rows:
the existing unit-table reads are in the Squadron loader, not the Container body path.
`Idle_Chase_Range`, `Guard_Chase_Range` and `Attack_Move_Response_Range` are movement
coverage rows with a partial `Container`/`SpaceUnit` scope: loaded fighter-locomotor
bodies read them and target preparation consumes their formation diversion allowance
(FT-02, WHE-SQ-02). Ordinary nonfighter ships and Container team dispatch remain open;
a Squadron loader read does not establish that Container path.
Remaining movement gaps include `Container/Autonomous_Move_Extension_Vs_Attacker`,
`Container/Max_Speed` and `Container/Min_Speed` (legacy EAWR-649).
`Container/Targeting_Max_Attack_Distance` retains its separate combat coverage (legacy EAWR-650).
The same audit retains `foc-ignores` for `SpaceUnit/Number_per_Squadron` and
`Squadron/Is_Bomber` (TCFA-14), scopes `SpaceUnit/Squadron_Capacity` to galactic
packing (TCFA-03), keeps `Squadron/Max_Squad_Size` partial for results scoring
(TCFA-06), and defers `Squadron/Is_Escort` classification (TCFA-05).

## Settled questions from the unverified sweep

Question IDs are retained; these boundaries no longer require a new source read. Opaque evidence IDs identify ignored research receipts. Runtime acceptance and explicitly remaining clauses stay below.

| ID | Sourced disposition | Evidence |
|---|---|---|
| U-01 | Most recent service-registration first object traversal; each object runs periodic behaviours in attachment order, then its special/script/hardpoint services. Ordinary attachment follows general Behavior then SpaceBehavior XML lists. FS-18/19 now traces ordinary launch through that boundary: container before reverse-created members, independent of first-added-first roster notifications. This is per-object order, not global subsystem phases (WFO-12/15/17/24); UFS-14 retains exceptional registration/restore. | EUS-04; debug build EFS-32..35 |
| U-04 | Formation override maximum speed is set during layer mapping and updated-path acceptance, and reset during replanning (WMV-19). This was already sourced by the movement walk. | EMV-13 |
| U-05 | Settled by the debug build's constant initializer: `SpaceIdleMovementSpeed` defaults to 1 when the tag is absent; stock FoC and BFC author 0.0, which the idle reads unscaled (WSQ-05) (legacy EAWR-8117). WMV-14's idle drift defaults to disabled. | Previously sourced in this walk; debug build (legacy EAWR-8117) |

## Unverified, and what would settle it

- **U-02** Creation/presence settled by WMV-18: a starting team registers a position formation,
  and completion preserves it. Retail S-99's 4150-unit chase is the WMV-15 check on a team whose
  fight has begun (space-fighters FT-08); the remaining destination-stack and diversion timing
  differences need measurement.
- **U-03** Narrowed by FS-20/FC-41/42: ordinary team assignment passes the actual player-direct
  flag into both direct and pursuit state; a held autonomous mismatch notifies the team
  locomotion, and roster notification/pairing is independent of diversion admission.
  What remains is the runtime age of an admitted/refused formation destination and its
  acquisition before a later member turn, FSC-24/UFS-16/18. Fresh debug build EFS-35/36;
  earlier EUS-37 was a bounded unresolved lookup, not a competing verdict.
- **U-06** A retail capture of two squadrons launched by one carrier idling side by side would
  confirm WSQ-09 on screen (two holds 120 or more units apart): the capture-mod Lua staging of
  hardpoint breakoff debris can spawn two squadrons at one point and let them idle.
