# Space fighter squadrons: launch, flight, attack runs and losses

## Applicability

- Product: Star Wars Empire at War: Forces of Corruption, tactical space, the M2 fixture
  ([m2-skirmish.md](../../plan/phase-2/m2-skirmish.md)). Data comes from the FoC profile of the
  retail corpus: the carrier and station files (`Starting_Spawned_Units_Tech_0`,
  `Reserve_Spawned_Units_Tech_0`, `Spawned_Squadron_Delay_Seconds`, the `HARD_POINT_FIGHTER_BAY`
  hardpoints), `squadrons.xml` and the craft files.
- Bounded question: how carriers and stations launch fighter and bomber squadrons and replace lost
  ones, how a squadron's craft fly, how they attack a capital ship and another squadron, and how
  craft die one by one. Fighter spawning and simulation (legacy EAWR-75).
- Source tags: **research** (the FoC debug build, read under the clean-room rule; evidence IDs
  E75-nn are opaque and their map stays private), **recording** (the fixed-force trace S-16 and the fighter spawning and simulation
  trace S-28, fog revealed, AI suspended, [tests/fidelity](../../tests/fidelity/README.md)),
  **data** (a tag or value in the FoC files), **project** (a remake decision) and **unverified**
  (not established; the remake picks the least visible behaviour).
- Related notes: the squadron's sensor and its team container ([space visibility](space-visibility.md)
  V-03), craft target choice and fire ([space weapon fire](space-weapon-fire.md)), priority sets
  ([space targeting](space-targeting.md) R-09), damage ([space damage](space-damage.md)), capital
  ship movement ([space movement](space-movement.md)).
- Out of scope: other abilities (space ability implementation),
  presentation (live battle presentation), land garrisons and the AI (tactical AI host). The player's squadron orders are FO-01 to
  FO-03 (battle world UI and squadron selection).

## Interface

- Content: `MotionTable::squadrons` (`SquadronTable`, built by `units::motion_table`): per craft
  type its flight (`CraftProfile`), per squadron type its craft and formation offsets
  (`SquadronProfile`), per `SPAWN_SQUADRON` type its spawn entries, delay and fighter bays
  (`SpawnerProfile`). An empty table behaves exactly as before the fighter spawning and simulation work: nothing launches and craft never
  move.
- State, hashed only when present ([replay format](../replay-format.md)): per squadron craft its
  roll, pitch, yaw, velocity and flip flag; per squadron its spawner, entry, roster, mode (idle or
  escort), anchor, target and next scan frame; per spawner its hangar (next service and spawn
  frames and, per entry, the squadrons alive and left).
- Outputs: launched craft and their team container enter the snapshot as new units with the next
  stable IDs; craft positions and rotations change every frame.
- Cadence: the craft phase runs every logical frame (1/30 s) in the movement phase; the squadron
  target scan runs before the targeting phase; the hangar service runs after the unit systems.

## Rules

### Launch and replenishment

- **FL-01** (research E75-01, E75-25) A spawner's
  `SPAWN_SQUADRON` behaviour is serviced every 30 frames. Its first service is its creation frame
  plus a synchronized draw of 0 to 29 frames. The remake draws it keyed by the seed, the frame and
  the unit (project, like the targeting draws of space-weapon-fire P-02).
- **FL-02** (research E75-02) The first service builds one entry per `Starting_Spawned_Units_Tech_0`
  row: at most its count alive at once, and its count plus the matching
  `Reserve_Spawned_Units_Tech_0` count (0 when absent) to launch in all; a negative reserve never
  runs out. This means **every** negative signed reserve, including `-2`, rather than only
  the stock `-1`: preserve the authored count when loading and accept it at the squadron-table
  boundary. The hangar uses its internal unlimited sentinel when initializing live bookkeeping.
  The remake's replacement accounting uses this same sign test under WPR-56: an unlimited
  prior profile has no finite consumption to subtract from the replacement's budget.
  Starting counts remain subject to their separate nonnegative validation (FL-24). The first service may launch at once.
- **FL-03** (research E75-03, EWSL-05/07; debug build E6234-01) A service launches only when the next-spawn frame has come and a
  fighter bay stands: a destroyed destroyable bay no longer launches, and a spawner without a
  standing bay launches nothing. The space eligibility check does not reject a disabled bay:
  a bay restored disabled at 0.1 health by a station upgrade can launch both authored and free
  pending companies. Its weapon remains disabled under the weapon hardpoint rules.
  A spawner with `DEFEND` active launches nothing (no M2 unit has it).
  Deadline equality is eligible; there is no extra service interval after equality.
- **FL-19** (owner confirmation, 2026-11-08; debug build E6364-01..04) Hangar ownership is independent
  of the locomotor: a mobile object with `FIGHTER_LOCOMOTOR` and `SPAWN_SQUADRON` can use its authored
  complement and a standing bay. The locomotor still controls its flight; its hangar follows the same
  readiness and launch rules as other mobile spawners. A spawned object's own hangar is independent
  of how that object entered the battle.
- **FL-04** (research E75-03, E75-05) The entry is chosen from a random start in cyclic order: the
  first entry with fewer squadrons alive than its count and some left to launch. Launching
  increments its alive count and uses one of its left (an unlimited entry stays unlimited).
- **FL-05** (research E75-04) After a service that could launch, the next-spawn frame is the frame
  plus trunc(`Spawned_Squadron_Delay_Seconds` x 30).
  The existing space-body loader and hangar consumer also apply to selected
  `DummyStructure`, `HeroUnit`, `Mission_Object`, `Props_Wave`, `SkirmishSpaceUnit`,
  `SpaceBuildable`, `SpaceHero`, `SpaceProp`, `Space_Unit`, `SurvivalSpaceUnit`,
  `Template`, `TransportUnit` and `UnderConstructionShip` bodies with
  `SPAWN_SQUADRON` and a standing bay. Synthetic inherited, fractional-override and
  explicit-zero cases qualify that path through actual hangar services: ten seconds
  launches again at frame 300, 4.5 seconds at frame 150, and zero at frame 30 after a
  first launch at frame zero. The thirty-frame service cadence still applies (FL-01).
  This qualification does not cover unselected type metadata, deployment or other modes.
- **FL-06** (research E75-06 to E75-08) The squadron leaves a randomly chosen standing bay. Every
  craft starts at the bay's attachment bone, facing along the bay's spawn vector (the bone's X
  axis times `Fighter_Bay_Flyout_Distance`, default 1) and flying along it at its maximum speed.
  The craft are created in `Squadron_Units` order, then their team container.
- **FL-05a** (debug build: spawner setup, hardpoint world position, fighter-bay spawn vector, single-ship
  and squadron space launch) The hangar keeps every `HARD_POINT_FIGHTER_BAY` hardpoint as a bay,
  whether or not its `Attachment_Bone` resolves. Without a resolved attachment bone the bay point is
  the hardpoint's `Fire_Bone_A`, and the spawn vector is zero, because it is read from the attachment
  bone's transform (the debug build asserts; the release build goes on). With neither bone the bay
  point is the world origin (the debug build prints an error). With a zero spawn vector the launch
  end equals the bay point: a single ship's WSL-16 free-spot ring is centred on the bay point, a
  station squadron holds the bay point, and the heading from two coincident points is zero (FM-27).
  The craft's initial velocity there is the retail normalization of a zero vector times its speed,
  which is **unverified**; the remake launches it at full speed along heading zero. Halo's
  `UNSC_Supply_Depot_HP` (fire bones on ROOT, no attachment bone) is such a bay.
- **FL-07** (research E75-08) A squadron from a mobile spawner (a ship) escorts it; one from a
  station holds the end of the spawn vector.
- **FL-08** (research E75-09; debug build E6234-02) When a launched squadron leaves the session (its last craft died),
  its entry's alive count drops. If every entry up to and including that one was full before the
  drop, the next launch waits a full delay from that frame; otherwise the running delay stands.
  This writes the launch deadline while the space hangar is idle; it does not restart the
  periodic service phase (FC-28/47). The fullness check uses the entries through the lost entry only:
  a deficit in a later entry does not prevent this reset.
- **FL-09** (research E75-04) A human player's spawner with `DEPLOY_SQUAD` waits for the player.
  No pinned M2 spawner has the ability. Manual deployment follows FL-17 and FL-18.
- **FL-17** (debug build, DS-R01 to DS-R04) In space, an eligible human-owned hangar
  with `DEPLOY_SQUAD` retains a ready-to-deploy state instead of launching automatically.
  Subsequent hangar services leave that state waiting. AI-owned hangars continue ordinary
  automatic launches. The ability is non-modal and belongs to the object, rather than its team.
  Its readiness requires the retained ready state, at least one surviving fighter-bay hardpoint,
  the ordinary ability admission checks and a finished recharge. Nebula contact disables it.
  Readiness uses the existing ability status, UI and Lua paths. The retained hangar state is
  included in canonical state and checkpoints; ordinary hangars retain the same canonical bytes.
- **FL-18** (debug build, DS-R03 to DS-R06) Each admitted activation selects one eligible
  authored entry through FL-04 and launches its squadron or single ship through the existing
  bay path (FL-06, WSL-16). Starting counts limit simultaneous live entries; reserves limit total
  replacements, including unlimited authored reserves. There is no separate ability spawn type
  or count. The activation returns the hangar to idle and starts its `Recharge_Seconds` countdown.
  Its next hangar deadline is the activation frame plus trunc((`Recharge_Seconds` - 1) x logical
  frames per second); a deadline before the current frame is equivalent to immediately due.
  This manual deadline replaces `Spawned_Squadron_Delay_Seconds`, which still spaces automatic
  launches. The remake stages an admitted request for the same tick's partitioned hangar pass
  and ordered birth commit, keeping the existing command/service phase boundary (FD-01).
  The ready state is consumed and recharge begins even when selection creates no object.
- **FL-11** (owner decision, reserves follow the original) Skirmish carriers and stations relaunch lost
  squadrons from their reserve. Setup reads the `Reserve_Spawned_Units_Tech_N` column that the owner's
  tech level selects (FL-20, independently of the starting column), the hangar service replaces a lost
  squadron from the reserve by FL-02, FL-04 and FL-08, and an entry with no reserve left launches nothing.
  Stations created from a multiplayer skirmish station marker launch nothing (FL-13, WSL-04); a map-placed
  base or carrier launches only when its map record stores the flag (FL-13). This replaces the earlier fixture-only rule that the skirmish table ignored
  `Reserve_Spawned_Units_Tech_0` and never replaced a lost squadron. Controlled contracts: C-01 and the
  station garrison tier cases (FC-28, WSL-11); installed stock data: G-F11 (S-28 launches a reserve squadron).
- **FL-10** (recording S-16, S-28) The Acclamator launches its first squadron 27 frames after tick
  zero and the second 150 frames later (FL-05 with its 5-second delay). In S-28 the TIE fighter
  squadron is lost around tick 417 (the loss comparison below lists 418) and the reserve squadron
  leaves at tick 597. These sampled observations do not establish the exact detach callback
  frame: a callback at 417 with that phase would permit 567, whereas a callback at 418 would
  permit 597. Do not infer a strict deadline comparison from this recording; FL-03 is inclusive
  in the debug build. Every craft of a launch starts at one point, 15.4 units ahead of and 8.8 below
  the carrier's origin, nose 45 degrees down.
- **FL-12** (debug build, carrier-arrival evidence EFCA-01 to EFCA-07) A newly reinforced
  `SPAWN_SQUADRON` unit has the same hangar as a starting unit. Creation schedules its first
  service by FL-01; the first service initializes its entries and launch deadline by FL-02.
  Hyperspace suspends the locomotor, so the hangar keeps its service cadence but cannot launch.
  Landing resumes the locomotor; the next eligible hangar service may launch immediately.
  `Spawned_Squadron_Delay_Seconds` spaces subsequent launches by FL-05, rather than adding
  another delay after landing. Setup chooses the owner's tech level, falling back to the nearest
  lower authored `Starting_Spawned_Units_Tech_N` column; the Victory authors only column 0.
  Space launches use the surviving fighter-bay hardpoints and their attachment points/vectors
  (FL-03, FL-06), including hero ships that author the same behavior. The squadrons are garrison
  units outside the tactical population list; only the reinforced carrier uses population.
  The remake stages carrier IDs at birth and registers them through the starting-unit initializer,
  then applies the arrival gate in the partitioned hangar service. Reserves apply as for a starting unit (FL-11).

- **FL-13** (debug build, skirmish-garrison evidence ESG-01 to ESG-06) (legacy EAWR-1198)
  Garrison spawning has an object flag, independent of the authored starting and reserve rows.
  Creating a generic `SPAWN_SQUADRON` object enables it. Creating a station from a multiplayer
  skirmish station marker disables it on that station. A map base or carrier is not created that way: it
  keeps the flag its map record stores (TED mini 41, docs/asset-formats.md; a record without it reads as
  off). Stock maps store it on for 15 objects, all in story maps, so a map-placed base or carrier
  otherwise launches nothing until a script switches it on (`Set_Garrison_Spawn`). The piracy mission at
  Mandalore shows it: the original's map-placed pirate station launches no fighters, frigate or patrol
  craft (bench run 2026-12-02).
  Station upgrades copy the old object's flag to the replacement. Disabled stations service
  their hangars but never select an authored starting or reserve entry, so upgrading cannot
  create a campaign garrison. The faction's free skirmish starting squadrons remain separate
  units and survive station upgrades. A separate player pending-reinforcement path handles
  depletion of those starting squadrons (FL-14).
  The remake retains the flag in entity storage, records false values in replay extension 3,
  and binds them through the sparse `GSPN` canonical state block.

- **FL-14** (debug build, free-garrison evidence EFG-01 to EFG-06) (legacy EAWR-1685)
  Free skirmish starting companies register their actual objects with their player: a squadron
  registers its craft, excluding its team container; a generic company registers its object.
  Removing the last registered object starts `Garrison_Reinforcement_Delay_Seconds` only when
  no pending reinforcements or delay already exist. Partial depletion and losses of authored
  carrier garrisons do not start it. When the delay expires, the player copies the faction's
  `Space_Skirmish_AI_Default_Forces` into its pending list in authored order, including repeats.
  The player timer pass follows object/hangar service (WSL evaluation order); a queue that
  matures this frame cannot launch until a subsequent eligible hangar service. This includes
  a zero-delay full depletion that coincides with a due hangar pass.
  An intact space `STARBASE` bay considers the first allied player's pending list after its
  authored garrison availability. It removes the first template and uses ordinary bay launch
  and hangar cadence (FL-01, FL-05, FL-06). The born objects belong to that player and register
  for subsequent depletion; these births use no purchase credits, pool or population shares.
  Pending forces wait for an eligible bay and survive station upgrades. Quit players do not
  replenish. The stock playable factions author 20 seconds; timing is unverified by capture.
  The remake partitions player timer/registration updates, then commits claims in stable
  station-ID order. Optional replay extension 5 and canonical `GARR` retain the binding,
  registered live IDs, timer and pending queue; recordings without a binding retain their bytes.

### Flight

Capacity (FL-02, FM-10; debug build: space-squadron creation, team membership and spawn-data setup):
authored craft, spawn entries and bays use dynamic lists; 64 craft/entries and 255 bays are not
retail limits. The remake retains authored member order and diagnoses entry/bay counts that
cannot fit its 32-bit draw and state indices. Session resource exhaustion remains an error.
`Max_Squad_Size` controls authored team grouping (FL-06). Successfully created craft are
partitioned in input order into chunks of `min(remaining, maximum)` for both placed and
bay-born rosters; the default maximum is 10. Craft IDs are committed before the new team
IDs, and chunks retain member order. The existing placed first-company ID is retained.
A 186-craft roster with maximum 200 remains one team. Stock/roster-at-most-maximum cases
retain the existing single-team creation path by construction; synthetic boundary tests
cover this path, without claiming a broad replay comparison.
Skirmish visual-slot capacity remains separate from simulation roster capacity (legacy EAWR-4626).

FL-06 additional debug-build evidence (legacy EAWR-4625): team creation advances its cursor only by
the chosen chunk size. Zero cannot advance; a negative maximum cannot consume the positive
roster. There is no safe nonpositive fallback in this path. **Remake guard:** malformed,
fractional, nonpositive or out-of-signed-32-bit maxima skip the offending type, reporting
its type, tag and authored value, while unrelated types still load. Starting lobby and placed
companies referencing that skipped definition are omitted, keeping the battle playable with
its other valid forces; the loader's named authored-value diagnostic is retained. This is input validation,
not a claimed retail recovery rule. No stock roster limit is used.

The bay caller receives only the first created team: only that team subscribes to bay
replenishment and receives the bay's escort/position order. Other teams keep creation defaults;
the team-creation call leaves every team unmarked, then the bay explicitly marks only the
first returned team as a garrison and subscribes it to detachment. Craft are marked separately
inside the craft-creation loop. Thus tail teams keep the unmarked creation default; their
subscription is independently absent. Losing one of those tails does not release the authored launch slot. Losing the first team
permits one complete replacement roster, even while a tail survives. Per-craft movement and
team outcome preparation remain partitioned; stable births and team chunks use the existing
ordered creation commit. Tactical type power follows the separate guarded PG-08 scale; the
scale does not depend on live depletion or the size of the final chunk.

- **FM-01** (research E75-10, E75-23) A squadron craft is flown by the fighter locomotor once per
  frame. Its `Max_Speed`, `Min_Speed`, `Max_Rate_Of_Turn`, `Max_Lift` and `Max_Rate_Of_Roll` are
  scaled by `Object_Max_Speed_Multiplier_Space` (1.2); `Max_Thrust` and `Strafe_Distance` are not.
  Recording: the TIE fighter cruises at 5.4 and the bomber at 3.6 units per frame (S-16).
- **FM-02** (research E75-11) The craft's facing is a roll, a pitch (positive lowers the nose) and
  a yaw in degrees. To head for a point the point is taken into the craft's frame (unyawed, then
  unpitched); the yaw and pitch toward it are clamped to [-180, 180).
- **FM-03** (research E75-12; debug build: the heading step, squadron attack-run eye check) Turning: the wanted roll is
  minus the yaw change clamped to `Bank_Turn_Angle`; the roll moves toward it by at most
  `Max_Rate_Of_Roll` times the unused share of the turn budget. The yaw turns by at most
  `Max_Rate_Of_Turn` per frame, and not at all while the craft still leans the other way. The yaw
  change is the whole heading change still to go toward the aim point, not the frame's step, so
  the bank is the size of the turn left, up to `Bank_Turn_Angle`: a wide turn banks fully and
  levels out over its last `Bank_Turn_Angle` degrees, a small correction banks by its own size,
  and a craft reversing its turn (an S-bend) rolls through level before it yaws the new way. The
  roll is part of the object's facing, which FoC draws as it is: the bank is simulation state, not
  a presentation animation. With the M2 values (FM-01) the X-wing, TIE fighter and TIE interceptor
  bank up to 40 degrees at 6 degrees a frame, the Y-wing 70 and the TIE bomber 30 at 3.6.
  Debug-build bank-angle value read and turn-to-roll mapping: the authored bank angle
  is preserved, including 360 and negative values, with no 0..90 clamp or angle wrap
  on loading. The turn limit checks the lower bound (minus the bank angle) first,
  then the upper bound (the bank angle). With a negative bank of -40, a wanted yaw
  below 40 therefore targets -40 roll; a wanted yaw at or above 40 targets +40 roll.
- **FM-04** (research E75-13) The pitch changes by at most `Max_Lift` per frame.
- **FM-05** (research E75-14) The speed moves toward the wanted speed by at most `Max_Thrust` per
  frame; the velocity is the speed along the facing, and the craft moves by its velocity.
- **FM-06** (research E75-11; debug build: the heading step and the flip service, squadron attack-run eye check) A craft
  that wants to turn more than 170 degrees outside idle flight (and has lift) pitches over instead
  of turning: it holds its yaw and aims its pitch 180 degrees nose up (nose down when the aim point
  lies below its nose), so it climbs at `Max_Lift` a frame. At the start of the first frame its
  pitch has passed 90 degrees, its facing is re-expressed turned about: yaw and roll plus 180
  degrees and the pitch mirrored about the vertical, less one `Max_Lift` step. That is the same
  rotation, one step further round the loop. The aim point now lies ahead, so the craft flies the
  top of the loop upside down while it pitches toward it and rolls upright at its roll rate
  (FM-03's wanted roll follows the small heading change left): an Immelmann turn, all of it
  simulation motion in the facing. With the X-wing's 4.8 degrees a frame it passes the vertical
  about 19 frames after the turn starts, its nose points back at about frame 31 (1 s), some 110
  units higher (the loop's radius, speed over rate, is 57 units), and the roll out that began at
  the vertical leaves it upright at about frame 48; it then pitches down to its layer (FM-08).
  The direction is chosen separately from each craft's own local target pitch, including on
  later frames of the flip. There is no leader/follower sign override (debug build: heading,
  moving service, waypoint and formation upkeep). A moving leader looks along the path at
  its layer height; a follower looks ahead along the leader's velocity, at the layer height
  plus its turned slot (FM-11, FM-14). Those different targets can send the followers through
  the opposite vertical half loop, as the owner's reversal footage shows.
- **FM-07** (debug build: the locomotor's heading step, its speed step and the object's facing
  setter; recording S-28; fighter movement-facing correction) A craft travels where its nose points. Each frame it first turns
  (FM-03: the yaw by at most `Max_Rate_Of_Turn`, the roll leaning into the turn), then pitches
  (FM-04: at most `Max_Lift`), and only then sets its velocity to its speed along the new facing,
  pitch included (FM-05). There is no separate direction of travel, so a craft never slides or
  climbs sideways and never waits for its facing to line up before it moves: it flies on while it
  turns, on the arc its speed and turn rate give (FM-11's turn radius). The roll, pitch and yaw are
  the object's facing, and FoC draws that same triple, so a climbing or diving craft shows its
  pitch. The remake draws each craft's whole rotation and turns it between two frames along the
  shortest arc (`presentation::live::interpolate_units`). Before the fighter movement-facing correction work the viewer drew only the yaw
  and the roll: in S-28 the launched craft climb to their layer at 0.5 units per frame, nose up
  60 to 89 degrees, and were drawn level and rising sideways, while the sim's velocity stayed
  within the trace's precision of the facing. Between ticks the viewer also turns an unpitched
  craft's roll the short way (squadron attack-run eye check), so a craft rolling upright through 180 degrees out of a loop
  does not spin a whole turn between two ticks.
- **FM-27** (debug build; vertical heading correction) A direction whose X and Y components
  are both zero has yaw zero, including straight up, straight down and the zero direction.
  The direction-to-facing conversion selects this before evaluating the planar angle; it
  does not reuse a previous heading or derive one from another axis in that conversion.
  **Inferred; rotation read-back unverified:** the remake applies that direction convention
  to a vertical rotation's projected forward axis as well. This prevents an undefined planar
  angle from aborting the session; a retail rotation read-back has not been traced.
  Nonzero directions retain the existing angle result.
- **FM-28** (debug build: the space movement coordinator's order issue and its guard-target
  choice; retail captures, Underworld Mandalore piracy for the attack, debug build with Remake 4.0
  for the move) **A move is not held back.** When one move order goes to squadrons, hero fighters
  and ships together, every unit leaves at once and flies straight to its own place around the
  point; no squadron or lone fighter first flies to a ship. Measured with the fighters near the
  ship, about 1000 units behind it and with two ships apart: X-wing and Y-wing squadrons and the
  frigate fly their own top speed of 90 units a second (`Max_Speed` 3), the two hero fighters
  `Boba_Fett_Slave_I` and `Slave_I` 120 (`Max_Speed` 4) ahead of the frigate. Unexplained: in two
  of the runs Boba Fett's ship also flew at about 90 for part of the way. No squadron waits or
  slows for another on the way, so in a move that carries ships the squadrons take their FO-09
  places but not the shared lanes (FO-10) or their pacing (FO-11).
  **An attack is held back.** An attack that a group with ships as well as squadrons takes first
  sends each squadron to escort (a guard order) the group's ship nearest it, by squared 3D
  distance from the squadron, never the attack's target; the attack waits behind that escort. When
  the escorted ship has stopped (it no longer follows a path and no planned start is waiting) or is
  gone, the squadron takes the attack (a stop where it is when that target is gone). A group
  without a ship and every other order keep their ordinary handling; any new order replaces the
  waiting one. A solo fighter (a hero ship such as Slave I, no squadron) escorts the same way and
  flies at its own speed (legacy EAWR-10528). So squadrons sent to attack with Tyber Zann's frigate fly
  with it and strike when it stops, instead of reaching the Mandalore station's laser cannons
  alone. **Project:** each squadron picks its own nearest ship; the debug build gathers
  overlapping fighters into one group that picks one ship (not verified by a recording). FoC's
  escort also ends when the escorted ship's own order is a hold, which the remake reads as "a
  planned start is waiting" and keeps the escort; attack-moves are not diverted (not verified).
- **FM-08** (debug build: the locomotor's height correction; space-movement MV-11; fighter movement-facing correction) In space a
  craft changes height only by pitching. FoC's direct height correction (keeping clear of terrain
  and water, at most `Max_Lift` per frame) runs only in land mode. A squadron reaches its
  `Layer_Z_Adjust` height (FM-11, FM-21, FA-07) by pitching toward it; a capital ship keeps its
  height and flies level (space-movement MV-11).
- **FM-10** (debug build: roster removal and formation assignment; WSQ-51/57) The squadron's
  first live craft leads it; member k of the current roster flies the k-th `Squadron_Offsets`
  slot. Removing a craft closes the gap, so later survivors move up one slot. A roster index
  beyond the authored offsets uses (0, 0, 0), including a team with no offsets (debug build:
  formation-offset lookup). Malformed authored vectors remain diagnosed.
- **FM-11** (research E75-18) Forming up: a craft flies toward the leader's position plus a turn
  radius (360 / turn rate x speed / 2 pi) along the leader's velocity, plus its own slot minus the
  leader's turned by the leader's facing (FM-14), easing its height toward the wanted one.
  The easing distance is the absolute pitch divided by the current lift budget, times the greater
  of wanted and current speed. The lift includes the formation catch-up scaling (FM-13), so
  a faster-catching follower uses its increased pitch budget for this height approach too
  (debug build: formation upkeep).
- **FM-13** (research E75-18; debug build: forming up hands its slot point to the heading step;
  fighter movement-facing correction) A squadron keeps its formation by steering, not by placement: every follower heads for its
  slot point (FM-11) under the same turn, lift and thrust limits as any other flight (FM-02 to
  FM-05), scaled up only while its wanted speed exceeds `Max_Speed` (FM-12). Nothing moves a craft
  onto its slot directly, so a follower out of place turns and flies back into it nose first.
- **FM-14** (debug build: the team's service, its facing upkeep and its slot assignment; squadron attack-run eye check)
  The slots turn with the leader's whole facing. Every frame the squadron's team container takes
  its leader's facing (roll, pitch and yaw) and turns every `Squadron_Offsets` slot by it. A
  follower's slot point (FM-11), its formation error along the leader's travel (FM-12) and its
  idle trail point (FM-20) all use the turned slots, so the formation banks, climbs and loops with
  its leader: in a 40-degree bank the X-wing wingmen 15 units to either side hold slots 10 units
  above and below the leader's level, those 30 out 19 units, and climb or dive to keep them.
  Before the squadron attack-run eye check work the remake turned the slots by the leader's yaw only, and a squadron turned as a
  flat plate (G-F4). The container's own rotation and placement take the leader's facing every
  frame too (walk WSQ-53), so its selection box turns with the squadron.
- **FM-12** (research E75-18, recording S-28) A follower's speed eases between half and one and a
  half times the wanted speed to close its error along the leader's velocity, once the squadron's
  largest slot error along the leader's facing exceeds `Squadron_Formation_Error_Tolerance`
  in absolute size (WSQ-52). Equality keeps the wanted speed. Ahead of its slot the share toward the slow
  bound is clamped to [0, 1]. Behind it FoC bounds the share toward the fast bound only below, at
  0, so a far-behind follower extrapolates past 1.5 times the wanted speed: in S-28 a follower
  reaches 12.0 units per frame behind a leader at 5.4. The fighter launch and simulation review asked for a cap at 1.5
  times; FoC has none, and the remake adds none there. Its one bound, below, lies far higher.
  The share is the gap over the distance needed to brake from the greater of the fast bound and
  the current speed to the wanted speed, so it grows without limit as the wanted speed nears zero.
  FO-11 produces such speeds in ordinary group moves: a squadron nearly level with the one furthest
  ahead of its place flies at what is left of the blend toward the formation minimum, which is zero
  for craft that author no `Min_Speed` (WMV-48). FoC's formation target speed tests only that the braking
  distance is positive (debug build), so its floats carry such a result on. **Project:** the formula
  is FoC's and only its result is bounded, to 1,024 units a frame either way; a step of it that Q24
  cannot hold saturates the same way. Every result inside the bound is unchanged. The bound: a craft
  never flies faster than the speed asked of it (FM-05), and from 1,024 at a thrust of 1 it comes to
  rest within 524,288 units, whose square Q24 still holds. A craft with less thrust would need longer
  from 1,024, but does not get near it: FoC's fighters with `Max_Thrust` 0.1 (the V-wing, Luke's
  X-wing, the Millennium Falcon; `Max_Speed` 5 to 6) gain under 21 units in a frame asked for 1,024,
  since FM-11 scales their thrust by the speed asked over `Max_Speed`. The next braking distance is
  measured from that higher speed, so behind a crawling squadron the request drops again. Without the
  bound a battle stopped when a craft asked for some 200,000 units a frame (legacy EAWR-9857). A braking
  distance that rounds to zero in Q24 keeps the fast bound, as before.
- **FM-20** (research E75-15) Idle: the squadron holds a point. Within 90 units of it the leader
  circles it 60 units out; the followers trail the leader (its position plus 40 frames of its
  velocity plus three quarters of their slot offset, turned as FM-14 says). Outside that the craft fly at `Min_Speed`, except on a guard order of a unit (debug build: a guard of a unit is a move to the unit; the launched-escort case, FM-21, is unverified and keeps the idle hold, plan question Q1): there they fly at their own `Max_Speed` outside the near zone, half the craft's attack distance (at most `Space_Guard_Range`) from the unit, and at most twice the unit's `Max_Speed` inside it, also inside the 90-unit circle below, where the idle ratio does not apply to a guard. Deviations and gaps: the 90-unit circle geometry still runs for a guard (unverified whether retail keeps it); retail's far speed is the formation maximum (the slowest member) while the remake uses each craft's own `Max_Speed`, which only matters for a mixed squadron; the near zone is measured to the hold point, which is an idle cell's point (up to the idle cell size from the unit) once FM-24 claims one; retail takes the unit's formation speed while it is on a formation move (unverified), and the remake path copy is not modelled.
  Inside it every craft wants half its own distance to the point over the leader's (at least one
  unit), with no cap, and the leader aims 60 units out, turned by ten over its own distance in
  radians (debug build: the idle service). The remake divided by at least one unit there (dogfight craft dispersion): a
  leader that ended a move within a unit of the point then aimed across it every frame and came to
  rest on it, and a wingman far from the point wanted half its distance per frame and flew off at
  up to 1974 times its maximum speed (the nightly soak, long-battle invariant soak). After a fight the leader now holds an
  idle cell's point (FM-24, exclusive squadron idle cells). The point is the leader's own desired
  point (debug build: the idle service reads the team leader's locomotor), which a squadron placed
  by ordinary skirmish creation begins on: its craft are placed and initialized before team
  attachment, which preserves their desired points (WSQ-58, debug build). The staged teleport
  reaches the same hold independently (S-97 capture: every leader's desired point is its spawn
  point at sample zero). The container's point at the formation centre is not that hold.
  The remake held the container's point
  there (fighter time-to-kill investigation): each leader, a slot away from it, aimed back past it and turned the wrong way,
  its banking slots sent the wingmen climbing where the original's dive, and the half-distance
  speed carried them off at up to six times their maximum speed into the enemy's reach.
- **FM-21** (research E75-08, recording S-16) An escorting squadron holds its carrier's position at
  the craft's `Layer_Z_Adjust` height, and drifts back to it at idle speed after a fight (S-16:
  the bombers return at about 1.1 units per frame). Once its leader is within a cell's size of the
  carrier it holds an idle cell around it instead (FM-24).
- **FM-23** (debug build; walk 1 WSQ-08; exclusive squadron idle cells) Idle squadrons are kept apart by an idle grid: cells
  of 120 units, rows along y, odd rows shifted half a cell along x, a cell's point its centre at the
  craft's `Layer_Z_Adjust` height. A cell holds at most one squadron, of any side. Both grids are
  laid from the space map box's low corner (walk dogfight WDF-05): the row is the truncated
  `(y - min_y) / size`, an odd row moves x back half a cell and x is clamped to `min_x`, the column is the
  truncated `(x - min_x) / size`, and a cell's point is `min + index x size + size / 2` (foc-battle-world-ui WU-27).
- **FM-24** (debug build; walk 1 WSQ-09, WSQ-11, WSQ-14; exclusive squadron idle cells) A squadron that reverts to idle (its
  move ends, FO-02, or its ordered attack ends without a new target, FD-09, it is back from a diversion, FT-08) holds an idle cell's point
  instead of the point it was given. It keeps a cell it already holds; otherwise it takes the
  cell under the point when that is free, else searches rings around that cell, row by row from
  the low corner, and takes the free cell whose point is nearest the given point (squared, in the
  plane; the first strictly nearest). At most 64 cells are examined, the first one included; with
  none free it holds the given point. The claims run serially in ascending container ID. So two
  squadrons that go idle at one point hold cells at least a cell apart, and after a fight the
  leader is up to 85 units from its point, not on it (FM-20, dogfight craft dispersion). FoC's escort is a move to the
  escorted unit that ends in an idle cell (walk 1); the remake's escort (FM-21) claims a cell
  around the unit once its leader is within 120 units of it, and gives the cell up when the unit
  is more than 120 units from the cell's point (project).
- **FM-25** (debug build; walk 1 WSQ-02, WSQ-39, WSQ-49, WSQ-58; exclusive squadron idle cells) A squadron gives its idle
  cell up when it moves, takes a target or gets any order but a face. A launched or tick-zero
  squadron and one given a stop hold their point without a cell until they next revert to idle.
- **FM-26** (debug build; walk 1 WSQ-50; exclusive squadron idle cells) While a squadron holds an idle cell its team
  container stands on the cell's point.

### Attack runs

The attack destination retains a live hardpoint independently of the team's explicitly
ordered hardpoint (WSQ-13/15/18; debug build, distant-station evidence EDSH-01 to EDSH-08).
An explicit hardpoint is used while it stands; an ordinary attack, or a lost attachment,
selects the standing attachment by the attacker's priority and then distance (OR-24).
Selection is retained while the craft flies, rather than changing to whichever attachment
is nearest each frame. A command coordinator and active target share one choice from their
first member across their formations; independent orders and autonomous singleton teams
keep separate choices. Its world position supplies the approach destination, the planar
strafe-distance check and the attack-run nose-cone check. The parent object's soft radius
still extends the strafe reach. The flight and path-refresh readers use the same attachment;
the weapon keeps its own firing-range and aim rules. The remake resolves attachment geometry
in partitioned staging and commits it in squadron order, and checkpoints retain the choice.
Contracts use two flight profiles against a station whose only live attachment lies outside
the body's strafe circle: both must reach weapon range and damage it. Explicit attacks,
rotated station attachments, attachment loss, explicit ion activation, coordinator sharing,
independent orders, serial retaliation retargets, checkpoint continuation and 1/2/4/8 equality
are covered by the same session fixture.

Replacement cadence remains a fidelity seam: the debug build reselects an absent/destroyed
attachment on the movement coordinator's `MovementReevaluationFrameCount` phase and reads
the object centre in between. The remake's squadron coordinator identity retains a command
key, but not that allocated coordinator phase. It therefore publishes a shared replacement
on the next flight frame; post-object path readers use the centre while the retained
attachment is destroyed. No replacement clock is inferred from the command key.

- **FA-01** (research E75-16, FS-01) While the leader is farther than `Strafe_Distance` plus the
  target's soft radius (in the plane) and the squadron's approach is over (FA-07), every craft heads
  straight for the target at maximum speed. The soft radius is the one the combat geometry gives
  (space-targeting WWP-21): ordinary space team containers and craft use their type's radius.
  The ideal team box belongs to the specialized formation-team locomotor reader; merely having
  a movement formation does not enable that reader (walk WSQ-15; UFS-35 numeric control).
  A type that omits `Strafe_Distance` has 300 (debug build: the value a freshly constructed type holds before its tags
  are read; the retail executable's constructor stores the same 300); an authored 0 stays 0. In the stock data this is
  IG-2000, Slave I, the Millennium Falcon, Houndstooth, Luke's X-wing, the TIE prototype and the V-wings. Without
  that distance a craft turns back onto a target it is already passing, inside its own turning circle (157 units for
  IG-2000), and loops around it with its nose never on it: in the Kessel piracy battle IG-2000 circled a defence
  satellite for 25 000 ticks without firing a shot.
- **FA-02** (research E75-17) Within that radius the leader keeps heading for the target while it
  lies within 45 degrees of yaw and of pitch ahead of its nose.
- **FA-03** (research E75-17, E75-19) Once the target leaves that cone the leader forms up ahead
  on its own velocity: it flies on past the target until FA-01 turns the squadron around for the
  next run.
- **FA-04** (research E75-17) The followers always form up on the leader inside the strafe radius.
- **FA-05** (recording S-28) Recognisable result: the squadron closes at full speed, passes over
  the corvette, turns out and comes back; the corvette's shield falls first (S-28: 600 to 329 by
  tick 300) and it dies at tick 883.
- **FA-07** (research FS-01 to FS-03, target collection order and fighter approach; research E452-03, live attack-order input; recording S-28) A squadron that
  takes a new target, or is given a player attack order (the debug build's attack order plans every
  craft's move to the target, also when the target is the one it already had), first flies an
  approach: while its leader is beyond the FA-01 reach, every craft forms up (FM-11,
  FM-12) at its maximum speed at its `Layer_Z_Adjust` height, and the leader looks along the
  squadron's path instead of along its own velocity. The approach ends for good the first frame
  the leader is within reach (FoC then clears the squadron's path); a later run from beyond the
  reach is FA-01's straight dive. The craft are out of combat on the approach and in combat on the
  dive (DG-26: FoC's directed combat clears the adjustment and only the path approach sets it). The path
  is FoC's planned move to the target; the remake takes it as the straight line in the plane from
  the leader to the target, re-aimed every frame (unverified, G-F8). Recording S-28: the first
  wave closes level about 20 units above the corvette (the craft's layer is 0, the corvette's -20)
  in distinct formation slots, and passes 16 to 51 units from the corvette's centre; before the target collection order and fighter approach work
  the remake's craft dived straight at it, pairs of them merged into one position, and the
  followers passed 120 to 160 units off its sides after a loop at the reach.
- **FA-06** (debug build: the fighter's directed-combat service and its attack run; walk WSQ-18; retail bench capture
  fb1216, Kuat M12) Only a target that is a team is fought as a squadron. Within the reach (or in a shared cell) the
  debug build tests the attack target for team behaviour: with it the squadron dogfights (FD-01 to FD-12, squadron
  dogfight pairing and chase); without it, it gives up its combat cell and makes attack runs. A craft without a team
  (WSQ-05: a type with the fighter locomotor that is no squadron and authors no `Create_Team`, such as FoC's Millennium
  Falcon, an escort with `Number_per_Squadron` 1) is therefore attacked like a ship with FA-01 to FA-04's runs, by a
  squadron or by a solo fighter (WHE-SQ-02), also when the two share a combat cell, and acquiring it pairs no craft to
  chase it (WSQ-20); a solo fighter is not paired either. A craft whose type authors
  `Create_Team` is a team of one (WSQ-05a) and is still dogfought. This replaces the remake's earlier chase of any lone
  craft target (research E75-21), and with it three earlier pins: a solo fighter attacking a solo craft no longer joins a
  cell or chases; the strafe reach of a lone fighter target shows as the end of the approach (FC-74), not a cell; and a
  solo fighter attacking a squadron that turns on it (FD-04) no longer chases. In the debug build a craft without a team
  gets no acquisition pairing (WSQ-20), and its in-cell pairing (FD-06) starts only once its target squadron records a
  cell; a squadron that turns on it makes runs and records none. A solo fighter that joins a squadron's existing
  dogfight cell still pairs and chases (WHE-SQ-02). Retail M12 (five games, minutes 4 to 7 after the
  Rebel fleet arrives): the TIE craft that fire at the Falcon stand at a median 419 to 529 units from it, on runs. A
  squadron's team container still counts as a craft target here (project, unverified) (legacy EAWR-424): outside a dogfight its
  leader chases it and the others form up.

<a id="dogfights-457"></a>

### Dogfights

The combat cells are the grid of foc-battle-world-ui WU-25 (400-unit cells, odd rows shifted by
half a cell, from the space map box's low corner, WDF-05, WU-27). The sim owns them since the squadron dogfight pairing and chase work and
publishes each squadron's cell in the snapshot; the world UI draws the icons from it.

- **FD-01** (debug build: the fighter's directed-combat service) A squadron whose target is a
  squadron (a craft target stands for its squadron, FO-04; a craft without a team is none, FA-06) dogfights while its leader is within
  the FA-01 reach of the target (strafe distance plus the target's radius, in the plane) or while
  it records the same cell as its target. Otherwise it leaves its cell and flies FA-01 to FA-07.
- **FD-02** (debug build: the fighter-vs-fighter service) While the target squadron records no
  cell, the squadron records the WU-25a cell without joining it; its leader heads for the target
  at full speed and the others form up at the target's height.
- **FD-03** (debug build: the fighter-vs-fighter service and the cell point) Once the target
  records a cell, the squadron joins it. A craft within 400 / sqrt(2) of the cell point (in the
  plane) fights (FD-05 to FD-07); outside, the leader heads for the cell point, which lies at the
  craft's `Layer_Z_Adjust` height, and the others form up at that height.
- **FD-04** (debug build: the fighter-vs-fighter service; recordings S-97, S-98) Retaliation: once
  a craft of the attacking squadron is within reach of the cell point, the target squadron takes
  the attacker as its target, unless it is on a move or already targets a squadron. The debug
  build also skips a target using the ion cannon shot or lucky shot ability: the remake skips a
  squadron whose team `ION_CANNON_SHOT` is on (the Y-wing squadron, AB-60 to AB-69); no ability
  applies `LUCKY_SHOT` yet (fidelity list). The
  cell must be the target's own, so a squadron attacking a ship (no cell) never retaliates: in
  S-98 the TIE bombers keep attacking the corvette while the X-wings shoot them down. An idle
  squadron turns on its attacker through its own scan (FT-02): in S-97 the TIE squadron, given
  no order, targets the X-wings 84 frames after their attack order.
- **FD-05** (debug build: the follow test and the follow step) A craft can follow another within
  its `Targeting_Max_Attack_Distance` (3D) and within 90 degrees of yaw and 90 degrees of pitch of
  its nose (the offset in the craft's frame, as FM-02). Following, it turns and pitches toward
  the other craft (FM-03, FM-04) and flies at that craft's current speed, or at its own
  `Min_Speed` once closer than its `Minimum_Follow_Distance` (X-wing 25, TIE fighter 50).
- **FD-06** (debug build: the fighter-vs-fighter service; the chase timer) Pairing: a craft within
  reach of its cell point whose chase timer has run out looks through the enemy squadrons joined
  in its cell, in the cell's order, each squadron's craft in roster order, and chases the first
  craft whose own chase timer has run out and which it can follow (FD-05). Both timers start at
  ten seconds (300 frames) and the chased craft drops any chase of its own, so a craft is chased
  by at most one other at a time and a chased craft does not chase for ten seconds. The remake
  lists each scanning craft's candidates in the partitioned `dogfight-chases` phase from the
  frame's start and commits them in ascending craft ID, re-checking both timers: FoC services the
  craft one after another, and the commit's re-check gives the same pairs (project).
- **FD-07** (debug build: the fighter-vs-fighter service) While its chase runs and it is within
  reach of the cell point, a craft follows its target when it can (FD-05), else heads for it at
  full speed (steering around ships, FD-10). A craft with no chase, or a chased one, flies as
  outside the reach: the leader to the cell point, the others form up at the layer height.
- **FD-08** (debug build: the chase timer) A chase ends when its timer runs out, and the craft looks
  again (FD-06). A chased craft that dies ends the chase, and the chaser's timer runs on.
- **FD-09** (debug build: the directed-combat dispatcher, the new-target step, the end of combat)
  When the target dies, the squadron attacks the first enemy squadron joined in its recorded
  cell; with none, combat ends and the squadron leaves its cell. A target that changes sides or is
  lost from sight ends combat as well. What follows depends on who chose the target (debug build: the
  formation's order list and its lost-target step):
  - The squadron took it itself (its scan, its answer to a hit): the target was a diversion stacked
    over the squadron's order, and only the diversion goes. An idle squadron (never ordered, stopped, or
    with its move done) flies back to the point it held, as FT-08 says; an escort or a guard goes on
    with its unit, an attack-move with its route. On the way an idle squadron takes the next target
    within its range of that point, and the point stays the same.
  - An attack order named it, from the player, the AI's task forces or a script: the target was the
    order itself, nothing lies under it, and the squadron, idle, holds where its leader will be next
    frame at its layer height.
  FT-08 has the recorded way back of two idle squadrons. No recording shows the IG-2000 (no chase range) with a target
  that flees. A retail log of Underworld's Kessel
  without orders agrees with it: after its opening fights the IG-2000 (reach 900) holds its fire for 6,800
  frames, 2,800 of them with a Victory destroyer standing 917 units from its starting post and about
  340 from where the Acclamator it had fought died, and fires on that ship once it is nearer the post. S-16's bombers return to
  their carrier (FM-21).
- **FD-10** (debug build: the collision-avoidance step and its callers; research E457-07,
  model collision dispatch and primitives E6234-FD01) A craft
  steers around ships and static objects (units with a space layer; asteroid fields, ion storms and
  nebulae excepted) while forming up, idling, closing, on a run and heading for a chased craft it
  cannot follow; never while it follows (FD-05). When its look-ahead segment (its velocity times
  two over its turn rate in radians, twice that for the leader) hits a ship and it is inside the
  ship's box grown by its speed, and did not start inside the ship, it heads away from the ship's
  centre at its minimum speed and then flies straight on for 15 frames. The collision shape is
  the transformed bounds of the model's first `COLLISIONBOX` sub-object when supplied, even
  when that sub-object is hidden or not marked collidable; otherwise it is the model's
  eligible collidable meshes. Type scale, model/bone placement and unit rotation apply.
  A rotated `COLLISIONBOX` bone uses the axis-aligned bounds of its transformed corners in
  model space, conservatively enlarging the box before the unit's world rotation applies.
  A box reports a start contained in it, including its boundary, and avoidance skips that hit.
  Meshes are two-sided surfaces: only contacts strictly between the segment endpoints count,
  and they do not report volume containment. A mesh exit therefore remains a surface hit;
  its enclosing bounds must not supply the starts-inside flag. Pose-hidden meshes and destroyed
  attachments are excluded. Draw-hidden collision proxies remain collidable; draw visibility
  is separate from pose hiding. The ordinary collision mask used by avoidance excludes shield
  surfaces even while shields are up (E6234-FD02, debug-build shield collision setup).
  The remake borrows immutable loaded geometry behind a conservative sphere and traverses
  its trees without allocation. Animation-driven visibility beyond the reference pose remains
  outside the simulation's current model geometry, as for projectile collision.
  The obstacle centre is the unit position, rather than the tracking leaf's offset centre;
  it anchors both the conservative sphere and the turn-away direction. A zero-radius
  footprint with model geometry remains an obstacle through the derived model radius.
  Solid impassable map props use the same model geometry without gaining combat target
  admission. Only a solid prop with no authored box or eligible mesh falls back to its
  footprint sphere, including models whose meshes are all pose-hidden or shield-only.
  A lenient geometry-build or validation failure also retains this warned footprint
  fallback rather than dropping the solid prop's avoidance profile.
  The remake's nearest point on the broad-phase look-ahead divides by the
  look-ahead's square. When a craft all but stopped has a look-ahead whose Q24 square rounds to
  zero, the share comes from the exact raw products, clamped to [0, 1], as the float division by
  the tiny square gives it (fighter fixed-point division correction, project).
- **FD-11** (debug build: the craft-to-craft avoidance routine has no callers) Craft never avoid
  each other: squadrons may pass through each other, and two craft of a dogfight may overlap.
- **FD-12** (owner, 2026-09-28; recording S-97) A dogfight stays near its squadrons' layer
  height. In S-97 (X-wings against TIE fighters, both at layer 0) 90 % of the craft heights lie
  within 100 units of the plane and the highest and lowest craft reach 173 units; the fight's
  centre stays within about 100 units of one point in the plane for 1300 ticks. The height
  comes back because every craft without a running chase heads for the cell point, or forms up,
  at the layer height (FD-03, FD-07), and a chase lasts ten seconds at most (FD-06). The remake's
  S-97 on the FoC tables (the fidelity trace): 90 % of the heights within 127 units (132 before the retail dogfight outcome comparison work), the extremes
  at 290 (one TIE fighter's dive) and the craft's pitch spread as retail's (half the samples
  within 41 degrees of level against retail's 34, 99 % within 89 against 91). **The trace's
  limits are fitted to the remake, not to retail:** the test allows a band of 150 units
  (`BAND_LIMIT`, retail 100) and an extreme of 320 (`EXTREME_LIMIT`, retail 173) so that the
  remake's 127 and 290 pass. The gap is on the fidelity list (FD-12).

### Targets

- **FT-01** (debug build: the fighter's directed-combat service and the object fog test; AI bombing-run departure) A
  squadron keeps its target while the target lives and the owner sees it. The fog test is FoC's
  forced one, so an AI owner's squadrons respect fog here (`AIUsesFogOfWarSpace` = `False` only
  relaxes the unforced queries, space-visibility V-09). A fogged target does not stop the squadron
  while it still flies the approach its attack planned (FA-07): FoC keeps flying the path and
  attacks once it sees the target. Only a squadron with no approach left, or one whose target is
  fogged when the approach ends, drops the target. After an ordered attack it idles where its leader flies (FoC: the
  leader turns the team's direct attack off and every craft reverts to idle at the leader's
  position plus its velocity, FD-09). Under an attack order the squadron then goes on to where the
  target was last seen (FO-03); a target it took itself it leaves for its own destination (FT-08).
  The remake ends the approach at the FA-01 reach, where FoC
  ends it at its planned path's end (G-F8).
  Recording S-99 (dogfight craft dispersion): an idle X-wing squadron takes a TIE squadron that flies past it on a
  move and follows it about 4150 units across the map without turning back; so does the remake. FT-08
  says why the chase range does not end that chase.
- **FT-08** (debug build; walk 4 WMV-15 to WMV-17) A squadron leaves its destination (the point it
  holds, the unit it escorts or guards, its attack-move) for a target it took itself only within its
  chase range: `Guard_Chase_Range`, `Attack_Move_Response_Range` or `Idle_Chase_Range`, plus
  `Autonomous_Move_Extension_Vs_Attacker` against a target that damaged one of its craft or the unit
  it escorts (WTA-30). Every use of the test counts every live craft's record: a craft's own target
  scan and its offer of a find to the formation extend against an attacker of any craft of its squadron
  (debug build: a team counts as damaged by an attacker when any member is; probes bz1216, AI skirmish seeds 66
  and 68, where this extends 52 and 82 scans more and leaves the traces as they were), and the once-a-second test of a formation of several squadrons (FT-09)
  counts the craft of all of them (debug build). The range is measured in the plane from that destination, at an attack-move
  from a point that goes on along the route at the squadron's speed; at exactly the range it is over.
  A target beyond it must be attackable from the edge of the range. The test runs on FC-71's clock,
  once a second. On the way to the target it waits until the target has moved half the weapon reach;
  past the range the squadron then gives the target up. Once the fight has begun a team holding a
  point stays on its target (S-99), a lone craft stays while the target is in its weapon reach, and
  an escort always returns. The same goes for a target that dies, changes
  sides or is lost from sight (FD-09).
  When it turns back (debug build: the formation's lost-target step): called back out of a fight with
  its target in sight, at once. Called back on its way to the target, or with the target gone or out of
  sight, it waits until each of its craft has come to its next target scan, at least two frames, and
  until the path it was on is flown to its end. At that end, or where the fight ended, it claims the idle cell
  where its leader was (FM-24) and circles there, its container on the cell's point (FM-26); it gives the
  cell up when the wait ends. Its craft shoot at the old target while that is in reach, they go on scanning, and a
  find the squadron may divert for ends the wait. The squadron then flies back to the point as a move (FO-02) and claims an idle
  cell there (FM-24); an escort or an attack-move goes on with its order. On the way back its craft
  scan and fire, unlike on an ordered move (FO-01), and the squadron may divert again once it is
  within its range of the point; the point stays the same.
  Retail shows the wait: the craft of two TIE squadrons slow within about ten frames from 3 to 10
  units a frame to at most 2 and keep within 95 units of the plane, and their containers stand on cell points.
  Retail shows the way back (bench run of 12-13, Medium): two idle TIE squadrons that destroyed the Y-wings
  they fought, 450 and 590 units from their points, waited about 35 frames, flew back and held a place 44
  and 117 units from where they had started for the remaining 1,500 frames.
- **FT-09** (debug build: the space movement coordinator's per-frame merge, the formation's range check;
  bench runs of 12-13) Squadrons that left one unit for one target fly as one formation once they are
  side by side, and the once-a-second test (FT-08) measures that formation:
  - *Joining.* Every frame, two diverted formations with equal orders (the same unit escorted or
    guarded in the same way, the same target and target hardpoint) become one when their leaders' speeds
    suit (FO-07's test) and, on each axis, the centres of the leaders' world boxes are at most twice
    the summed half sizes apart. The one made first takes the other in and keeps its clock. The order of
    service, the hardpoint and speed conditions and the factor two are the debug build's; retail shows
    five joins, each when the craft's spans came within about 35 units of touching on that measure, and the older
    formation's clock on both squadrons afterwards.
  - *The middle.* The distance is that of the mean of the squadrons' centres, the range and its extension
    are those of the squadron nearest to that mean, and damage done to any craft of the formation
    counts for the extension. Retail, a standing Acclamator's TIE fighters and bombers against a Nebulon-B
    955 and 1100 units away: 141 of 141 tests agree with "called back at 1000 or more from the
    carrier, measured from the middle". A bomber squadron 1223 units out stayed with a middle at 887, and
    one at 1441 was called back with the fighters at 820, middle 1130.
  - *The call-back* is the whole formation's (retail: all four shared call-backs fell in one frame for both squadrons). All turn at once
    only if every craft of every squadron still has its target in sight and no path is left; otherwise
    all wait (FT-08), and they turn back once the last of them is ready. So too when the shared
    target dies (retail: both squadrons waited for the same 43 frames and turned in the same one),
    changes sides or is lost from sight (debug build).
  - *Leaving.* A squadron that takes another target by itself leaves with a formation and a clock of
    its own, and may join again (retail). One that dies leaves the rest measured without it, a new order
    ends its part in it, and after the way back begins each is on its own (debug build).
  - *Who joins* (debug build): any squadron or single fighter that escorts or guards a unit, launched
    or ordered there by a player, whoever owns it. Squadrons with no unit hold points of their own, so their orders
    are never equal and each is measured alone; so is one whose carrier is gone. Player, AI and script
    attack orders have no range test at all, and an attack-move's group flies as FO-07 says.
  Project: only the range test, the middle and the call-back follow the formation. In the debug build a
  joined formation also flies one path at one speed, waiting or undiverted escorts join as well, and
  an ordered group on an attack-move diverts as a whole. The list order of two formations that never
  shared a coordinator is their launch order there and the age of the diversion here, which can shift
  a first shared test by under a second.
- **FT-02a (negative leash)** `Guard_Chase_Range`, `Idle_Chase_Range`, `Attack_Move_Response_Range` and
  `Autonomous_Move_Extension_Vs_Attacker` are read as unchecked decimals (the loader strictness inventory, SKI rows), and
  mods author -1.0 in them (Alliance Rebellion, 53 solo craft types such as Wedge_XWing_Rogue). The squadron table accepts
  them within the coordinate bound; a negative allowance admits no diversion (the within-range tests refuse a negative
  radius, the scan reach below zero reaches nothing, the formation edge test returns false). Not verified against the debug
  build: the sign handling of the retail comparison; the least visible reading is used until a walk settles it. Table
  validation still refuses a magnitude beyond the coordinate bound and a negative `Squadron_Formation_Error_Tolerance`.
- **FT-02** (debug-build walk WSQ-42/43) Each craft prepares its own target scan around itself,
  on its own 30 + 0..15-frame clock. A present formation that permits diversion adds its allowance to
  `Targeting_Max_Attack_Distance`: `Guard_Chase_Range` when escorting or guarding,
  `Attack_Move_Response_Range` on an attack-move, otherwise `Idle_Chase_Range`. FO-01/05/06
  still gate diversion on a movement order. Sparse results are shared in ascending craft ID;
  after the first sharing member, later speculative scans of that squadron are discarded.
  The member-centred collection box supplies candidates; own attack reach or the formation's
  diversion admission accepts them. Guard diversion measures from the guarded destination.
  Starting teams retain their completed position formation (WMV-18). An autonomous split
  copies completion history and resets a completed position base to the team's current position.
  Outside the allowance circle, admission tests attack reach from its edge toward the candidate
  using the team's leader. Formation completion remains separate from the strafe approach.
- **WMV-18 destination-loss order** (debug build; retail attack-loss control) The
  coordinator converts a lost object base to the formation path end, or its centre
  position when that path is empty, before the later formation cancellation.
  The populated completed formation survives; the next accepted targeting
  notification can split it and rebase its position destination. The retail control
  loses its target at sample 61, accepts the other team at 62, and resumes directed
  combat at 63. Shared targeting still needs an accepted movement destination.
  Mobile launches and ordinary player escort/guard-of-unit bases acquire
  completion through WMV-18's generic sole-base producer. The model uses FM-24's
  arrived escort hold for the missing escort base path, with no completion during
  an active approach or member path. Loss after arrival preserves history. Loss
  before arrival retains the last hold point and waits for its cell claim before
  completing; conversion itself does not mark an unfinished move complete.
  Shared squadron mode/path state approximates the unmodelled per-member admission.
- **FT-03** (WSQ-42/45, space-weapon-fire T-05 to T-07) The craft's own priority set,
  suitability and better-target comparison apply in the persistent collection order, with a
  random player start. This includes the damaged-target and nearer-target preferences of T-07;
  it is not a strict priority-then-distance sort from the leader.
  Suitability and replacement evaluate the held team itself; FO-04 resolves a live craft
  separately for weapon aim and firing (the nearest for a unit weapon, a random one for a hardpoint).
- **FT-04** (recording S-16, S-28) The squadron engages a target about 1200 units from its carrier
  at once: the escort's chase range (1000) plus the craft's attack distance (500) covers it.
- **FT-05** (WSQ-43/47) A member's find is shared with all members, promoting an enemy craft to
  its team container. Only a member that held no target shares; a squadron without a target
  (after an order, the end of its combat or of its move) leaves no member holding one. Sharing uses the team's actual player-direct flag. WSQ-41 reads the base
  formation destination, not an autonomous override above an idle/escort base; such an override
  remains autonomous for the member. A new formation target starts the approach. An autonomous mismatch also
  notifies the roster for acquisition pairing (WSQ-46/20), before the ordinary cell follow test.
  An autonomous find carries the finder's best hardpoint, which every member holds and fires at
  while it stands (squadrons WSQ-65, WSQ-66).
- **FT-06** (recording S-28) A launched squadron takes no target for its first second. In all three
  recordings every launch (ticks 27, 177 and 597) slows from its launch speed to its idle speed at
  the carrier and turns on the corvette 30 to 35 frames later. Each craft is a new object at the launch, and every
  object's first scan comes 30 + a synchronized 0..15 frames after its creation (FC-06, debug build), which covers the
  recordings' 30 to 35.
- **FT-07** (research E75-28, E75-29, E75-30; WSQ-42/43) Without a squadron target a craft holds
  fire while its weapon countdowns keep running; its member targeting can still scan and share
  a find. In retail a
  squadron craft's own scan hands what it finds to its squadron instead of keeping it, the craft
  takes its target only from the squadron, and a craft idling in formation has its weapons
  disabled (no FoC type sets `Can_Fighter_Fire_When_Idle`). This covers the launch idle (FT-06):
  no launched craft fires in its first second. The recordings agree without testing it: in S-28
  every launched craft stays at least 1160 units from the corvette through that second, beyond its
  500-unit attack distance.

### Losses

- **FC-01** (research E75-09, space-visibility V-03) Craft die one by one by the damage rules;
  the team container follows its live craft and leaves with the last one, which releases the
  spawner entry (FL-08). When the leader dies the next live craft leads (FM-10). A killed craft
  leaves its squadron at once even when its dead copy spins away (fighter death outcomes, space-fighter-deaths
  SP-02).
- **FC-02** (project; debug build, space-movement PL-01) Every squadron company of the start is its
  squadron's team container. Its craft enter at tick zero each on its own free point near the spawn
  marker (the start's free-space search, one craft at a time), not on their formation slots, and
  form up from there (FM-11). The container stands at the centre of its craft (V-03).

<a id="player-orders-424"></a>

### Player orders

- **FO-01** (debug build: the fighter locomotor's move service and the team's move)
  A squadron takes a player's order as one unit through its team container. A move sends the team
  along its path: every craft forms up at its current maximum speed, with the leader looking a
  turn radius along the current segment and every craft easing to its layer (WSQ-10, WSQ-17).
  The fighter locomotor's own move entry does nothing; the team moves its members. The
  move drops the squadron's target and its escort. While it moves the squadron does not scan for
  targets (project: FoC's team is on a directed move; unverified against a recording). The way back
  from a diversion is not such a move (FT-08).
- **FO-02** (debug build: the fighter locomotor's move service) The move ends when the leader passes the half plane at the
  path's end: the line through the destination square to the move. Every craft then reverts to
  idle, holding the destination at its `Layer_Z_Adjust` height (FM-20). The remake's path is the
  straight line from where the squadron stood (project: no squadron path finding).
- **FO-03** project, unverified; the attack order: debug build, AI bombing-run departure (legacy EAWR-633) A stop holds where the
  squadron stands (idle there). An attack order makes the unit the squadron's target and starts
  its approach (FA-07), which flies to the target also while it is fogged (FT-01); once the target
  is gone the squadron idles where its leader flies. A face order changes nothing.
  **An attack order whose target is out of sight** (debug build: the formation's lost-target step, the
  end of the squadron's path, the idle cell claim; retail bench run of 12-14, three TIE squadrons) The
  order outlives the craft's target (FT-01), as a ship's does (OR-08, WMV-13). Out of sight means
  fogged for the squadron's owner, or stealthed while the squadron's own type cannot target stealth.
  - *The place.* The squadron keeps where its owner last saw the target. The first frame of the order
    records it without a sight test, so an order on an unseen target starts from where the target is. A
    squadron has no space layer, so its own place from the target is zero: it flies to that place itself.
  - *The flight.* The squadron flies to the place in formation, out of combat. When its owner sees the target
    on the way, it attacks at once. An order on a hardpoint first flies an approach planned in sight to its end,
    and its craft keep the hardpoint until the first flight ends (debug build: the craft let go only at the end of
    their path). Without a hardpoint the remake ends the approach when sight is lost and flies to the place.
  - *The end of a flight.* Once the leader has reached the place the squadron idles where its leader
    flies and claims the idle cell there (FD-09, FM-24); its container stands on that cell's point (FM-26).
  - *The test.* If the point is less than 40 units from the place in the plane (exactly 40 is not enough), the
    order becomes a move to where the container stands, the target is dropped and the squadron claims the cell
    under its leader anew.
    Otherwise the order stands and the squadron flies to the place again, as often as it takes. Cell
    points lie 120 units apart, so for most places the order never ends while the target stays hidden.

  In retail the three squadrons flew on to the last seen place while the target moved about 3,900 units
  away, stood on a cell point for two frames and set out again every 38 to 41 frames (median), 158 to 233
  times, until the recording stopped about three minutes later with all three orders standing. The end
  under 40 units (strict) is read from the debug build and not seen in retail. Not confirmed: whether the
  craft shoot at others in passing; the remake lets them, as on the approach (FA-07). This holds for attack
  orders from the player, the AI and scripts; a target a squadron took itself is no order (FD-09).
- **FO-04** (debug build: the attack order, the team-member choice, the team's nearest member
  and the turret's aim) An attack on a craft of a squadron targets the squadron's team container.
  A unit's own weapon fires at the squadron's live craft nearest its actual muzzle, or nearest the
  shooter's parent centre only when that parent has ordinary targeting (WWP-49), with no aimed
  hardpoint. Distance is spatial, with the first in team order on a tie. A **weapon hardpoint**
  (a ship's turrets, ordered or handed the team) does not take the nearest craft: the container has
  no hardpoints, so each firing attempt picks a random live craft of the team (one keyed draw:
  the session seed, frame, unit and weapon slot; never the worker count) and aims at it by the
  space-targeting R-10 search, not by its nearest hardpoint (WWP-19; random craft selection by ordered hardpoints (legacy EAWR-711)). The craft is chosen
  afresh at every use: FoC stores the container as the attack target and keeps no chosen craft, so
  a unit weapon moves to another craft as soon as that one is nearer (C-12). The one exception is a
  shooter's special-ability attack target, which FoC keeps while it is a member of the team; M2
  has no abilities (space-damage DG-02). The target lasts while one of its craft lives and is seen.
  A squadron chasing a squadron heads for the team's position (the formation destination keeps
  the team's own position in space) and treats it as a craft target (FA-06; project,
  unverified).
- **FO-05** (debug build: the player move with the attack-on-path flag and the formation's
  diversion test; research E452-02, E452-14) An attack-move given to a squadron (attack approach, attack-move and guard) is the
  team's move with the attack-on-path flag. To a point, the squadron flies it as FO-01 and FO-02
  say, but it scans for targets all the way, from its leader, within `Attack_Move_Response_Range`
  (300 on the FoC squadron containers) plus the leader's attack distance (FT-02); FoC measures that
  range from the move's tether point on the path, which the remake takes as the leader. Once
  there it holds the destination with the same range (FoC's finished attack-on-path move keeps
  its flag). To a unit, the squadron follows it as an escort does (FL-07) and scans with the same
  range around it, without making it the squadron's target (space-orders OR-12). A found target is
  kept by FT-01; the squadron goes on with the move once it is gone. The order drops the previous
  target. Project, unverified: the leader as the tether point, and the diverted squadron keeping
  its target where FoC's tether may break the attack off.
- **FO-06** (debug build: the escort order and the formation's diversion test; research E452-04,
  E452-14, E452-16) A guard given to a squadron is the team's move with the escort flag. Of a unit,
  the squadron escorts it as FL-07 says, scanning within `Guard_Chase_Range` (1000) of it. Of a
  point, it flies there as FO-01 says and scans only once its leader is within `Guard_Chase_Range`
  of the point (FoC's escort diversion measures from the destination, and refuses it while the
  craft is farther than the range from there); then it holds the point with that range. When the
  guarded or attack-moved unit is gone, the squadron holds where it was with the idle range
  (space-orders OR-08, OR-17). The order drops the previous target.
- Which code picks the craft (target scan order and formation approach): `CombatWorld::candidates` (space-targeting CO-03) is the
  broad-phase scan that finds attack-worthy objects in the first place, including a squadron's
  team container; it never resolves a container to one of its craft. `CombatWorld::resolve_target`
  and `CombatWorld::random_member` are the only places a team container becomes a craft, run on
  the already-known attack target right before a weapon fires (`UnitCombat::attempt`: the nearest
  craft for the unit weapon, a keyed random craft for a hardpoint; FO-04, C-10, C-12); neither
  consults the collection trees. A ship's hardpoint opportunity scan (space-weapon-fire T-05) can still hand
  different hardpoints different objects because it walks the tree in CO-03 order (G-F7), but once
  an object is a squadron's team container, FO-04's craft choice (random per attempt for a
  hardpoint) is what fires.
- **FO-07** (debug build: the space movement coordinator's composition step; squadron group-move separation) One move of
  several squadrons forms them into formations. The squadron farthest from the destination (input
  order on ties) starts one; its box is its formation radius doubled, widened in the plane to at
  least a third of its distance to the destination, and every remaining squadron whose own radius
  overlaps that box, and whose speeds suit it (each one's `Min_Speed` at most 0.9 of the other's
  `Max_Speed`), joins it. The others repeat this. A squadron alone flies FO-01 to the destination.
  FoC takes the world bounds of the team container where the remake takes its formation radius
  (project). In a move that also carries ships the squadrons only take their places, without
  lanes or pacing (FM-28).
- **FO-08** (debug build: the formation's row mapping and default extents, the team's formation
  radius; squadron group-move separation) A squadron's formation radius is its farthest `Squadron_Offsets` slot plus its
  craft's soft radius. In cells of 20 units a squadron is two radii wide and deep, and the
  formation's rows are the square root of the squadrons' summed areas times 1.1 wide.
- **FO-09** (debug build: the formation's row mapping, its order comparator and its two
  projection comparators; squadron group-move separation, in-flight squadron separation) A row holds squadrons of one order class, one type. FoC
  orders the classes heroes first, then by the type's `Targeting_Max_Attack_Distance`, shortest
  first, then by type name; the remake takes the craft's attack distance and then the type ID
  (project). Within its class the frontmost squadrons (along the move, from the formation's centre
  to the destination) fill a row while their widths fit, the first always; the rest wait for the
  next row. The row runs across the move from its right to its left in the order its squadrons
  stand, so the rightmost squadron takes the rightmost slot, with equal gaps between and around
  them. Each later row lies behind the last by half their depths, and the block is centred on the
  destination. Both orders are kept: a squadron in front stays in front of the ones behind it and
  one on the right stays right of the ones on its left, so four squadrons in a two-by-two block
  keep their corners, and four moved together hold a two-by-two block one squadron's width apart
  where before the squadron group-move separation work they converged on one point. FoC sorts both ways with an unstable sort, so
  squadrons exactly level or exactly abreast have no defined order; the remake keeps the
  command's order (project). FoC maps the block onto a form-up box on the path, level with the
  formation's frontmost squadron and at most 160 units along the path, facing along it (debug
  build: the oriented form-up box); the remake centres the same offsets on the destination
  (project, unverified: where FoC's final slots lie).
- **FO-10** (debug build: the fighter locomotor's waypoint and moving service, the formation's
  upkeep and initialisation; gameconstants.xml; in-flight squadron separation) The squadrons of one formation fly one path,
  not each a line to its own slot. In space FoC hands every member the formation's one path and
  starts it at once; the form-up path to a member's stage point (FO-09's box) is built only on
  land, so squadrons do not assemble before they leave. Every frame each squadron's leader heads
  along the path's direction, one turn
  radius (FM-11) ahead of itself and shifted to the left of that point by its lane steer; its
  craft form up on it (FM-11 to FM-14). The lane steer is the squadron's side error, its slot's
  offset to the left of the path less how far left of the path its team container flies, less
  `FormationMinimumSideError` toward zero and over `FormationMaximumSideError` (0.1 and 30), and
  zero within the minimum. It is that many world units at a look-ahead of one turn radius: with a
  54-unit turn radius at 5.4 units a frame a squadron 100 units off its lane aims 3.5 degrees
  toward it and closes the gap over about ten seconds. So squadrons moved together fly side by
  side on parallel lanes and drift onto their slots; with FO-09's order kept, squadrons starting
  close to their lanes never fly through each other (C-27). A wide line is different: two rows share
  each lane, and while a squadron is far off its lane FO-11's steering speed-up holds it at its
  `Max_Speed`, so the rows form late and a squadron of one row can drift across the lane of one
  in the other row still level with it (S-57: four X-wing squadrons 200 units apart come within
  12.3 units of each other near the end of the flight). Retail does the same (owner four-squadron group-move capture,
  2026-09-29): four X-wing squadrons in a diagonal line, moved together, keep their line and its
  order for about 15 seconds with no row splitting off, the two middle squadrons then close in
  until their craft intermingle for some 8 seconds, and the four settle into a turned two-by-two
  block about 20 seconds after the order; four squadrons in a loose clump spread at once into a
  two-by-two block that keeps its corners for the whole flight, as C-27.
  A squadron's move ends where its leader passes the line through its slot square
  to the path (FO-02; project: FoC's per-member half plane was not read). The remake's path is the
  straight line from the formation's centre to the destination (project, as FO-02). A squadron
  moved alone retains a zero-offset lane on its single open-space segment too. Its leader uses
  the same turn-radius look-ahead and height easing as the other craft (WSQ-10, WSQ-17), rather
  than aiming directly at the distant destination. The final segment's half plane is square
  to that segment (debug build: path tracker); crossing it ends the move for all craft together.
- **FO-11** (debug build: the formation's upkeep, forward offset and minimum speed; in-flight squadron separation) The rows
  keep their distance by speed. Every frame a squadron's deviance is the mean, over the other
  squadrons of its formation at least 20 units off their places relative to it, of how far each
  stands ahead of it along the path less how far its slot lies ahead of its own. A squadron behind
  its place flies at the formation's maximum speed blended toward its own `Max_Speed` by its
  deviance over the largest deviance (at least 12); one ahead of its place blends the same way
  toward the formation's minimum speed, the largest `Min_Speed` of its squadrons' craft
  (WMV-48), so no squadron stops to wait for another. Steering
  aside, it flies faster by the square root of one plus its lane steer squared, never faster than
  its own `Max_Speed`, and every craft of the squadron forms up at that speed. Four squadrons
  starting level fall into their rows within a second: the back row slows toward `Min_Speed`
  until it is within 20 units of its place. Project: the formation's maximum is the slowest
  squadron's `Max_Speed` (FoC keeps its own value, not read); FoC also caps a speed-up at the
  maximum plus the square root of twice the deceleration times the deviance or side error,
  applied from the formation member's resolved type (WMV-42/44); every moving squadron
  of the formation counts as a neighbour (FoC
  counts only a neighbour that is formation-moving too and whose current formation offset index
  equals the squadron's, taken from a per-object neighbourhood list; what that index and the list
  are was not traced, formation-upkeep neighbour verification). The team container's
  `Min_Speed` enters only the grouping test (WMV-49).
- Constants the space formation reads (debug build, in-flight squadron separation): `FormationMinimumSideError` and
  `FormationMaximumSideError` (the upkeep's lane steer, FO-10), wired. Land only (movement-constant coverage audit):
  `MaxLandFormationFormupFrames` and the skip-land-form-up flag gate the stage-point form-up path,
  which space never builds.
- Tags near FO-07 to FO-11 that the remake does not wire: `BetweenFormationSpacing`,
  `FinalFormationFacingMinimumAngle`, `FinalFormationFacingDeltaCoefficient`,
  `Rotate_Formation_Facing_Moves`, `Max_Formation_Area` and `Short_Range_Attack_Formation_Coefficient`
  (gameconstants.xml): which of them the space formation reads was not traced here (the movement-constant coverage audit checks
  the formation constants); the row mapping and the form-up box read none of them.
  `MaxJiggleDistance` is authored only on land infantry and vehicles, so a squadron's jiggled
  offset is its base offset.
- The order's state is hashed only while a move lasts, and its diversion (FO-05, FO-06) only while
  it is not idle, so a session without squadron orders keeps its hashes (docs/replay-format.md).
  A craft's chase and avoidance state and a squadron's combat cell (FD rules) are hashed only
  while they are set, so a session without dogfights keeps its hashes.

## Cases

The fixtures in `tests/replay/fighter_tests.cpp` pin C-01 to C-06 and C-09 to C-16 on synthetic tables,
`tests/presentation/space/fighter_heading_tests.cpp` pins C-17, `tests/replay/flight_tests.cpp`
pins C-18 to C-21 with FoC's X-wing values, `tests/replay/dogfight_tests.cpp` pins C-22 to C-27;
`tests/fidelity/test_squadron_trace.py` runs S-28 on the FoC tables (C-07).

The late-reversal contracts also compare WSQ-17 with a private five-X-wing open-space debug
trace. The native reversal starts at frame 751; the leader peaks at 109.801392 units, and the
first sample with every craft within one unit of its layer is frame 906 (frame 904 still has
a follower at -1.066090). At frame 901 the leader is at 0.158724, with followers at
-0.469523, -0.663341, -1.253026 and -0.843593 in authored slot order. The synthetic contracts
compare late heights within one unit, the leader's peak within 0.01, and elapsed regroup time
within eight frames: six frames of formation slack (25 units / 4.8 units per frame, rounded
up), plus the trace's two-frame sample interval. They retain the tighter synthetic all-below-one
check at tick 900 and hash equality on 1, 2, 4 and 8 workers. The production viewer's open-space
reversal at tick 900 has leader height 0.158725 and follower heights -0.526054, -0.479113,
-1.032070 and -1.043700; this is a separate measured starting pose, rather than the synthetic
fixture's exact starting slots.

- **C-01** A spawner of entries A (1, reserve 2) and B (1, no reserve) and a 150-frame delay launches
  at its first service, again 150 frames later, and nothing more while both are alive.
- **C-02** Losing A's squadron while both are alive makes the next launch wait 150 frames from the
  loss; losing B's (no reserve left) launches nothing. Controlled service-phase/loss/replacement
  triples are 15/571/735, 27/418/597, 27/417/567 and 27/416/567. Loss preserves the periodic
  phase, and equality launches immediately on a due service. A deficit before the lost entry
  preserves the old deadline; a deficit after it does not. These are clock contracts, not a
  claim that a recording exposes its detach callback frame.
- **C-03** With its only bay destroyed a spawner launches nothing.
- **C-04** A launched squadron's craft start at the bay facing along the spawn vector at full speed,
  and their container has the next ID after them.
- **C-05** A squadron scans the priority-1 candidate over a nearer priority-3 one, and ignores a
  unit beyond the chase range plus attack distance.
- **C-06** A hash of a launch, attack, loss and replacement session is the same with 1, 2, 4 and 8
  workers.
- **C-07** S-28 on the FoC tables with 1, 2 and 4 workers writes one trace: the first squadron at
  the first service, the second 150 ticks later, every craft at the recorded bay point and
  facing, the corvette's shield gone before it dies, and its death within 20 % of the recorded
  tick 883 (the remake: 772, see G-F7).
- **C-08** A launched squadron with an enemy in reach takes its first target one second after the
  launch (FT-06); until then no craft holds a target or fires, and then they fire (FT-07).
- **C-09** A squadron ordered 1700 units away closes at full speed (over 4 units per frame) and then
  holds the destination; a stop during a second move holds where it stood; an attack on a frigate
  far beyond its chase reach makes the frigate every craft's target and the squadron closes on it;
  the session hashes the same with 1, 2, 4 and 8 workers (FO-01 to FO-03).
- **C-10** A ship ordered to attack a squadron of five craft spreads its hardpoints' shots over
  several of its craft, not only the one nearest the ship, and a squadron ordered to attack it
  fires its unit weapons at its nearest craft; no shot goes to the team container; 1, 2, 4 and 8
  workers hash alike (FO-04, WWP-19). This is `CombatWorld::random_member` for hardpoints and
  `CombatWorld::resolve_target` for unit weapons, run once a target is known; it never scans the collection trees (CO-03) itself, so it is unaffected by C-13's
  approach and by which candidate order found the target in the first place.
- **C-11** (capital-ship fire against fighters, target collection order and fighter approach) A craft with a -1 out-of-combat adjustment carries it while idle and on
  the approach beyond its strafe reach plus the target's radius, and 0 on a straight dive beyond
  that reach after the approach and inside the reach; a type without the tag carries 0
  (space-damage DG-26).
- **C-12** A fighter whose unit weapon attacks a squadron that flies past it fires every shot at the
  craft nearest it at that frame (a gunship's hardpoints instead pick a random craft each attempt,
  C-10), so its shots move from one craft to the other; 1, 2, 4 and 8 workers hash
  alike (FO-04).
- **C-13** (target collection order and fighter approach) Beyond the strafe reach, a follower level with a leader and a target dead ahead
  dives straight at the target without the approach and turns toward its slot on the approach; the
  leader keeps level without it and climbs toward its layer height on it (FA-07).
- **C-14** (attack approach, attack-move and guard) A squadron attack-moving to a point engages a frigate 700 units off its way,
  on the way; the same move without the attack flag flies past it. Attack-moving to a friendly
  frigate, it follows that frigate and leaves an enemy 1300 units from it alone (beyond 300 plus
  500). 1, 2, 4 and 8 workers hash alike (FO-05).
- **C-15** (attack approach, attack-move and guard) A squadron guarding a friendly frigate engages an enemy 1300 units from it
  within two seconds (1000 plus 500). Guarding a point 2500 units away, it engages the same enemy
  once its leader is within 1000 of the point; a move to that point never does (the idle range
  is 200). 1, 2, 4 and 8 workers hash alike (FO-06).
- **C-16** (live attack-order input) A squadron ordered to attack a frigate 3000 units ahead and 400 below flies the
  approach: halfway there its leader still keeps its layer height, where a straight dive would be
  about 200 units down; the same after the order is given again. 1, 2, 4 and 8 workers hash alike
  (FA-07).
- **C-17** (fighter movement-facing correction) A synthetic carrier launches three craft nose down (FL-06) at a frigate above
  it. Over 300 ticks, every drawn craft's nose lies within 0.5 degrees of its travel over the tick
  that ends at the drawn frame (FM-07), half way through a tick it lies within half that tick's
  turn of the travel, and the craft pitch more than 20 degrees. A craft pitched from 80 to 95
  degrees (over the vertical, FM-06) is drawn half way over at mid-tick, a level unit draws no
  pitch, and a level craft rolling from 177 to -177 degrees is drawn upside down half way (squadron attack-run eye check).
- **C-18** (squadron attack-run eye check) An X-wing squadron (FoC's values and `Squadron_Offsets`) flies east, reverses and
  curves north: on every frame every craft moves by exactly its velocity, and the velocity lies
  along its nose within 0.01 degrees (FM-07).
- **C-19** (squadron attack-run eye check) In C-18 every yaw step leans into its turn, and the leader yaws at most
  `Max_Rate_Of_Turn` and rolls at most `Max_Rate_Of_Roll` a frame and banks the full 40 degrees in
  the curve. A lone X-wing facing a 135-degree turn rolls 6 degrees and yaws 3.6 on the first
  frame and banks 40 degrees by the seventh, left or right; a 5-degree correction banks 5 degrees
  (FM-03).
- **C-20** (squadron attack-run eye check) An X-wing flying east sent to a point behind it points its nose straight up,
  climbs over 80 units, heads west upside down 30 to 60 frames later and rolls upright within 40
  more; no frame turns it more than two lift steps plus a roll and a yaw step (FM-06).
- **C-21** (squadron attack-run eye check) A follower 15 units right of its leader climbs toward its slot when the leader
  banks 40 degrees left, dives when it banks right and stays level beside a level leader; in
  C-18's curve the squadron's heights spread over 5 units (FM-14).
- **C-22** (squadron dogfight pairing and chase, FD-01 to FD-04, FD-06) Squadron 10 attacks squadron 20 700 units away: it records
  a cell, 20 turns on it, both join one cell, and craft pair off one chaser to one chased, only
  across teams; 1, 2, 4 and 8 workers hash alike. The craft keep within 200 units of their layer
  height (FD-12).
- **C-23** (squadron dogfight pairing and chase, FD-06, FD-08) Every chase timer runs 300 frames, a chase ends when its timer runs
  out, and a craft whose chase ran out chases again.
- **C-24** (squadron dogfight pairing and chase, FD-09) An ordered attack ends when the target squadron dies and no other enemy is joined in
  the cell: the squadron leaves its cell and holds the idle cell where its leader was (FM-24).
- **C-25** (squadron dogfight pairing and chase, FD-10, FD-11) A craft flying at a frigate's centre steers once it is within the
  frigate's radius plus its speed and passes further off the centre than through a frigate without
  a space layer; two craft on crossing moves pass through each other.
- **C-26** (squadron dogfight pairing and chase, FD-04, S-98) A squadron attacking a frigate keeps it as its target while an
  enemy squadron engages it; the interceptors record a cell around it (FD-02).
- **C-27** (squadron group-move separation, in-flight squadron separation, exclusive squadron idle cells, FO-07 to FO-11, FM-24) Four squadrons moved together by one command
  hold four slots a squadron's width apart, and at arrival their centres stay at least a cell apart;
  moved one by one to one point they now hold separate idle cells too (FM-24). A squadron far from
  the others flies alone to the point. A two-by-two block keeps its corners, and a squadron of a
  shorter-ranged type heads its own row. In flight (while every squadron is on its move; after it
  each flies to its idle cell) the craft of different squadrons stay more than
  10 units apart and no two squadrons swap sides of the move while less than a squadron's width
  apart along it (before the in-flight squadron separation work: 0.10 units, as moved one by one). A squadron 30 units off its lane
  steers (30 - 0.1) / 30 units aside, and one 60 units ahead of its row slows to `Min_Speed`.
- **C-29** (in-flight squadron separation, S-57, FO-09 to FO-11) Four X-wing squadrons abreast, 200 units apart, moved 2400
  units by one command on the FoC tables: the trace is identical with 1, 2 and 4 workers; it
  reports the flight's closest craft of different squadrons and its lane crossings (12.3 units and
  none before the flight ends). Retail's capture of such a line (four-squadron group-move capture) shows the same late close
  pass of the two middle squadrons (FO-10).

## Unknowns

- **G-F1** (recording S-28) Resolved: runs 2 and 3 of S-28 bind all four bombers and all seven
  reserve fighters, as the debug build's spawn code and S-16 say; run 1 binds three and five, with
  the same launch ticks and deaths, so its missing slots are the recorder's slot binding. The
  remake launches every `Squadron_Units` member.
- **G-F2** Resolved by squadron dogfight pairing and chase (FD-01 to FD-12). The S-28 gap once filed under this ID, fighters
  circling at the corvette's sides, was the missing approach in formation (FA-07, target collection order and fighter approach).
- **G-F3** Resolved by squadron dogfight pairing and chase: craft steer around ships (FD-10) and never around each other (FD-11).
  The out-of-combat defense modifier is space-damage DG-26 since the capital-ship fire against fighters work.
- **G-F4** Resolved (free-space starting placements, debug build): the start places each craft of a squadron company by its
  own free-space search (FC-02, space-movement PL-01). Whether formation offsets turn with the
  leader is resolved too (squadron attack-run eye check, debug build): with its whole facing, every frame (FM-14).
- **G-F5** Member scans, their cadence, formation diversion and normalized squadron sharing
  follow WSQ-41 to WSQ-47. The initial launch delay is FC-06's first scan (FT-06);
  player command hand-off retains its immediate assignment; detailed formation destination stacks,
  collision-target fallback, formation-adoption target extents and diversion tether/attacker-extension handling
  remain outside this port.
  Member scan admission includes the target's facing-dependent hard extent (WSQ-45, AT-10);
  ordinary ship targeting retains P-04.
  Native priority-first implicit hardpoint assignment remains a separate targeting gap.
- **G-F7** (recording S-28) The remake's corvette dies at tick 772, 111 ticks before the recorded 883.
  History: 775 before the fighter launch and simulation review; 747 after it (the FM-12 cap alone; the other two fixes
  change nothing); 691 after the fixed-hardpoint weapon-arc change (with or without the cap); 685 with FT-06 and
  FoC's FM-12; 775 once craft fire only within their turret extents (space-weapon-fire W-09); 775
  after the capital-ship fire against fighters work. The capital-ship fire investigation found why retail's hits on craft 640 to 710 units out come in pairs (22 then
  14): a craft out of combat takes twice the damage (space-damage DG-26), and the corvette's
  lasers now lead their targets (space-weapon-fire W-10, W-11). The first wave now dies on
  retail's schedule, shifted by the earlier launch: fighters at 154 and 175 against 172 and 190,
  bombers at 362 and 454 against 379 and 446, and every launched craft dies (before the capital-ship fire against fighters work one
  fighter lived to the end). The target-collection and fighter-approach investigation found the two gaps that kept the later craft alive: the
  corvette's hardpoints took their candidates in ID order, so every hardpoint took the same craft,
  where FoC's collection trees hand different hardpoints different craft (space-targeting CO
  rules); and the squadron dived straight at the corvette, where FoC's squadron approaches in
  formation (FA-07). With both, the fighters died at 157, 176, 234, 262, 298, 340 and 572 (retail 172, 190,
  270, 274, 321, 338 and 418; before 154, 175, 249, 552, 563, 614 and 658) and the bombers at 359,
  430, 454 and 544 (retail 379, 380, 446 and 465; before 362, 454, 533 and 567); the corvette died
  at 781 (before 775). **the time-to-kill comparison's per-mesh collision change (space-damage DG-36, DG-37) moved these:**
  the fighters now die at 159, 160, 173, 259, 259, 559 and 572, the bombers at 354, 409, 453 and
  515, and the corvette at 772, 9 ticks earlier than before. The fighter that lived to 572 before the retail time-to-kill comparison work flew through the corvette unhit on its first
  run. Remaining differences: the keyed draws and the tree order differ from retail frame by
  frame (space-weapon-fire P-02, space-targeting G-01); from the last craft's death the
  Acclamator's lasers alone finish the corvette; the keyed service draw launches at 15 instead of
  27 (FL-01); and (FL-11, G-F11) the reserve squadron now launches in the remake too, at a different tick from
  retail's 597.
- **G-F11** (S-28 reserve timing; debug build E6234-01/02; recorded remake trace)
  The earlier replacement trace launches the initial fighters at 15, bombers at 165 and reserves
  at 735. Its last initial fighter is first absent at 571, also the destruction-event tick
  (the issue summary said 570). FL-08 gives deadline 721; the unchanged `15 + 30n` service phase
  next runs at 735. All initial fighter and bomber losses in the paired before/after traces
  agree: enabling the authored reserve adds the replacement without changing those earlier
  losses. Published retail observations give all initial fighters lost by 417
  ([recording summary](../../tests/fidelity/README.md)) and last death 418 (G-F7).
  The raw recording is no longer available, so its exact detach-frame mapping cannot be
  rechecked. Using 418 gives deadline 568 and next `27 + 30n` service 597, matching the recorded
  replacement. Our last fighter survives about 153 frames longer (571 - 418); the respective
  waits to replacement are 164 and 179 frames, so the launch gap is 153 - 15 = 138 frames.
  This identifies a combat survival gap, not a different five-second delay, strict deadline
  or per-craft reserve trigger. The next investigation is the corvette's target selection
  and hit opportunities against the last surviving fighter: candidate order (space-targeting
  CO-03/G-01) and per-mesh hit acceptance (space-damage DG-36/37), alongside the existing
  G-F5/G-F7 combat differences. Which of those rules causes the extra survival is still
  unverified; this research changes no runtime clock or replay baseline. FD-28's separate
  same-frame carrier-before-loss boundary remains open; it does not explain the earlier
  difference in fighter survival.
  **Installed stock-data check (skirmish reserves).** The same scenario on the installed stock tables
  with 1, 2 and 4 workers writes identical traces and launches at ticks 15, 165 and 765. The Acclamator
  authors one fighter and one bomber squadron as its tech-0 starting entries and two fighter squadrons as
  its tech-0 reserve, so the first two launches are the starting entries and the launch at 765 is a
  reserve squadron replacing a lost one (FL-11). The corvette is destroyed at 747 in this trace, before
  that launch, so the reserve does not finish it as it does in retail; that is the existing combat
  survival difference above, not a reserve rule. The run does not vary the owner's tech level or place a
  station: those are pinned by the synthetic hangar and garrison contracts named in FL-11.
- **G-F6** The leader of a moving squadron follows a planned path in retail (E75-20). The remake
  supports move orders and retains their straight open-space segment, using WSQ-17's look-ahead
  and height easing for every craft. Planning segments around obstacles remains unverified;
  the local craft avoidance still follows FD-10.
- **G-F9** (fighter movement-facing correction; resolved by squadron attack-run eye check, debug build) FoC's heading step adds or removes a whole turn
  from the wanted yaw change when it plus the yaw that undoing the roll amounts to (the roll over
  `Max_Rate_Of_Roll` times `Max_Rate_Of_Turn`) exceeds 180 degrees. The turn step then wraps the
  angle back into (-180, 180] before it uses it, so the adjustment has no effect: FoC turns the
  short way in yaw, as the remake does (FM-03).
- **G-F10** (dogfight craft dispersion) Resolved by exclusive squadron idle cells (FM-23 to FM-26): an idle squadron holds its idle cell's
  point, so a leader that ends a fight or a move is up to 85 units from it, not on it. On the
  nightly soak's 12 seeds that failed on speed (9000 ticks each, on the start before the free-space start placement work), the
  peak craft speed falls from 27.5 to 72 times the maximum (after the FM-20 fix) to 5.5 to 15
  times, and no seed fails on speed or slot crowding. Retail's S-97 and S-98 craft peak at about
  3 times; the rest of the gap is not traced.
- **G-F8** (target collection order and fighter approach) The approach path of FA-07 is not traced: where FoC plans the squadron's attack
  move and how the path runs past obstacles. The remake uses the planar line from the leader to the
  target. FoC also adds `Formation_Y_Offset_Coefficient` times the path's left normal to the
  leader's waypoint. The in-flight squadron separation investigation established its value (the lane steer, FO-10): for the approach's one-squadron
  formation it pulls the leader onto the path line; the remake adds it only on a group move.

## Fidelity list

- FD-04: the retaliation skip for a target squadron using `LUCKY_SHOT` waits for that ability
  (only the Red Squadron hero authors it); the ion cannon shot is checked.
- FO-01 / walk WSQ-59: an attack order given to one craft of a squadron still gives that craft its
  own direct target; what FoC does with it is not traced (a move given to one craft changes
  nothing on the craft, as in FoC).
- FT-01 (AI bombing-run departure): a squadron keeps a fogged target until its approach ends at the FA-01 reach; FoC
  keeps it until its planned path ends (G-F8), and its path end is not traced.

- FD-06: the remake commits chase pairs in ascending craft ID after a partitioned scan of the
  frame's start; FoC services craft one by one, each seeing the flight of those before it.
- FD-10: animation-driven collision visibility beyond the loaded reference pose is not modelled.
- FD-12: after correcting survivor slots (WSQ-51), S-97's 90 % height band is 137.36 units
  and its extreme is 257.45, against recorded 100 and 173.1. The unchanged limits are 150
  and 320. Keeping launch slots instead gives a failing band of 152.00.
- FM-12: the remake bounds a follower's catch-up speed at 1,024 units a frame; FoC has no bound
  (debug build). What its craft do on screen past it is unverified (no recording of a crawling group
  move with a follower out of its slot). Where our braking distance rounds to zero in Q24, FoC's
  float one may still be positive and extrapolate; that case is unverified too.
- FM-11: the debug build approximately normalizes the formation look-ahead direction; the
  remake uses exact Q24 normalization. A private numerical diagnostic changes S-97's height
  and casualties but leaves S-98's combat output unchanged; integer-only parity remains open.
- FD-13: the S-97 outcome still differs from the recording, and the cause is the chase, not the
  shots (retail dogfight outcome comparison). A shot log of both recordings (the debug build's object-weapon projectiles and every
  hit with its mesh, health before and after, and the hit's position) shows retail's fighters land
  as many of their shots as the remake's: 75 of 86 X-wing shots and 152 of 163 TIE shots in S-97,
  98 of 162 X-wing shots on the bombers in S-98, most of them on the craft sphere (space-damage
  DG-37: 121 of the 152 hits on X-wings, up to 48 units from the craft's centre); damage per hit
  matches (5, then about 3.1 with diminishing firepower). What differs is who fires: retail's TIE
  fighters fire 163 shots and its X-wings 86, while the remake's X-wings fire 165 and its TIE
  fighters 64 (after the dogfight comparison's W-06a burst rule and DG-37 world box). Over the fight retail's TIE
  fighters keep an X-wing in their cone about as often as its X-wings keep a TIE fighter (25 % of
  their live ticks each); the remake's X-wings 31 % and its TIE fighters 17 %, and the TIE fighters
  keep firing at the X-wing leader where retail's spread over the squadron. So the fight still
  ends one-sided: the remake loses no X-wing and all seven TIE fighters (the first at tick 448, the
  last at 1249), retail five X-wings from tick 706 and two TIE fighters. The chase geometry (FD-01
  to FD-06, the craft's speed in a dogfight) is the open cause. S-98 matches since the retail dogfight outcome comparison work: three
  bombers lost at 685, 1022 and 1030 (recorded 723, 929, 1110), 155 X-wing shots and 94 hits
  (recorded 162 and 98). `fidelity_dogfight_scenario_trace` holds both outcomes; S-97's limits sit
  at the remake's values and may only move toward the recording. The X-wings' shield recharge is
  not the cause: both logs show the same steps (3 points every 90 frames, 0.25 while the depletion
  cap holds, DG-13 and DG-15). Retail's X-wings take 30 or 31 hits each before they die, 0.8 to 2.0
  hits a second while under fire, 3.4 a second on the squadron, and recharge 4 to 13 points each
  (46.5 in all) against about 120 points of damage. The remake's X-wings take 44 hits in all, 1.2 a
  second on the squadron: 30 on the leader, 12 on one wingman, 2 on another. The leader recharges
  28.5 points over its longer spread of hits and ends with 4.7 hull, so the recharge saves that one
  craft; the other losses need the hits that are never fired.
  The WSQ-51 survivor-slot correction leaves S-97 first loss at 926 and X-wing/TIE losses
  at 0/6. In S-98 it moves bomber deaths from 678/1014/1128 to 678/951/1007, against
  recorded 723/929/1110: the second death improves, but the third is 103 ticks early and
  exceeds the unchanged 100-tick window by three. Native casualty agreement remains open.
  Those S-98 numbers came from generated tick-zero slots: the remake's bombers flew straight from
  the tick-30 order while retail's looped first and met the X-wings' order about 225 units further
  back, so FD-13 compared different intercepts. S-98 now starts at the recording's order frame
  (legacy EAWR-1617): every craft on its native tick-150 position and yaw, both orders at tick 1, and
  the recorded deaths counted from that frame (573, 779 and 960). There the remake loses all four
  bombers, at 403, 620, 694 and 755, with 156 X-wing shots and 112 hits (recorded 162 and 98) and
  no live-target redirect; the fourth loss and the early first three are open (FD-13).
- FM-06: the remake flips a craft at exactly 90 degrees of pitch, where WSQ-24 reads "past 90".
  Whether FoC's comparison includes 90 itself is unverified; the `flight` test pins ours.
- FO-07: "a third" of the distance is 0.33 in the remake; whether FoC's constant is 0.33 or 1/3 is
  unverified, and the group-move test pins ours.
- FO-07: the merge box uses the squadron's formation radius for the team container's world bounds;
  squadrons moved with ships are not handed an escort of a ship (space-movement FM-U5).
- FO-09: the classes are ordered by the craft's attack distance and type ID, not the team
  container's distance and type name, and there are no heroes; exactly level or abreast squadrons
  keep the command's order where FoC's order is undefined; the slots are centred on the
  destination, not on FoC's form-up box; the order comparator treats two types whose attack
  distances differ by less than a global equivalence radius as one class (the radius was not
  recorded), where the remake keeps every distinct type apart.
- FO-10: the path is the straight line from the formation's centre; each squadron's move ends at
  the line through its own slot. The FA-07 approach still flies without the
  lane steer. Retail's group move is an owner capture (four-squadron group-move capture, video, no trace): the remake's
  in-flight spacing is compared with it by eye, not measured tick by tick. Both show a wide line
  holding its order and forming its block late, with the two middle squadrons passing close.
- FO-11: the formation's maximum speed is the slowest squadron's; the deceleration caps are
  dropped; every moving squadron of the formation is a neighbour, where FoC counts only those with
  the same current formation offset index (formation-upkeep neighbour verification) (legacy EAWR-696); `Min_Speed` is the craft's. Also not modelled
  (debug build): a squadron in a moving-against-moving slowdown is skipped when the deviance is
  recomputed; a destination that enforces top speed sets every member to its own maximum, with no
  deviance at all; an escort's forward offset is averaged into the squadron's.


## FL-20: Generic mod-label hangar coverage

**FL-20 (current source audit; WSL-11/12, FL-13 and SG-CLS-01; HSA-01).**
The shared physical `SPAWN_SQUADRON` loader reads all six authored starting and
reserve columns from the resolved type, independently of its XML element label.
Ordinary skirmish builds owner-tech profiles using the first nonempty starting
column at or below that tech; reserves independently choose their first nonempty
column before matching the starting type. Negative reserves remain unlimited.
This qualifies loaded ship, craft and station hangars with valid launch content,
not every map-only object or a logical container merely authoring a list.

An empty selected tier already retries after an owner tech change, covered by the
existing station-garrison contract for the closed empty-tier retry work (legacy EAWR-6306). A populated hangar retains its
selected tier. The separate same-frame publication question remains with the
frame-service programme: general FC-28 cadence and FD-21 queue order do not by
themselves qualify which owner-tech change a first or retried setup observes.
This audit adds no service pass or timing change. The FL-13 object flag continues
to suppress authored garrisons on marker-created multiplayer stations; it does
not suppress ordinary carriers or the separate free starting-company mechanism.

## FL-21: Team creation reads its sizes from the creating type

**FL-21 (debug build, 2026-11-18; FL-06).** Team creation takes the creating
(purchased or placed) type and reads both `Max_Squad_Size` and `Create_Team_Type`
from that same type; the team container type it then creates is only the output
of `Create_Team_Type`, and creation never reads a size from it. A container type
that is referenced solely as a `Create_Team_Type` therefore ignores an authored
`Max_Squad_Size` during creation. Mods that copy the size onto such team containers
change nothing; the size on the creating type decides the chunking (FL-06). A
container type used directly as a creating type is not covered by this rule and
stays unclaimed.

## FL-23: Squadron refill after a space battle

**FL-23 (debug build, 2026-12-16).** Each craft, not the team container, belongs to
the campaign squadron, so losing the first team of a split squadron does not by itself
lose the squadron. After every space battle, before retreats, each owner's squadrons at
the planet are taken in fleet order. A damaged squadron first takes craft from later
damaged squadrons of the same type. Still short, it is full again when its living share
of its authored craft is at least `Squadron_Refill_Threshold` (code default 0.5; stock
data does not author it), and otherwise it is destroyed.

The pass visits squadron objects only. A company that deploys as a squadron (`Darth_Team`:
Darth Vader and six escorts) and a transport that arrives as its passenger's squadron are not
squadron objects: they stay out, and they neither give nor take craft. A hero squadron that is
itself a squadron object (`Rogue_Squadron_Space`) follows the rule.

The remake counts the craft of all its battle teams and reads which types are squadron objects
from the galaxy's movement types. The campaign stores no craft, so a
surviving squadron is full. Auto-resolve keeps or loses a whole squadron, so it has no
partial squadron to treat (gap).

After a land battle the original considers every company on the surface, on both sides
(legacy EAWR-13879). The MPTL company has its own regrouping rule (legacy EAWR-13880).

Played returns regroup both sides before retreat, including the first landing, raid transports
and reinforcements that entered the battle. Unused reserves in orbit stay unchanged.
Auto-resolve regroups only the transports still on the ground after retreat and control changes.
The remake skips companies carrying a known hero. `Is_Homogeneous` defaults to yes.
An explicit no keeps survivors together without regrouping only when the company has no
`Ignore_For_Reoptimization` value.

When `Ignore_For_Reoptimization` names a unit type, the last transport comes first.
Discard those units before counting either survivors or capacity. Regroup the others,
then create one fresh unit of the named type per remaining member, including replacements.
Even an undamaged company gets fresh support after a played or auto-resolved land battle.
A transport with only the named units left is lost. The original groups these companies
by type without checking the owner. The remake keeps owners separate so that neither
side receives enemy units (DEV-72).
An unbound name leaves the company out of regrouping.

For other companies the remake uses landed transport order. It moves living passengers between damaged companies of
the same owner and original type. At or above `Transport_Refill_Threshold` (default 0.5),
it fills missing types in the order of the company's list. That order is the remake's own choice.
This requires a land provider that preserves passenger identities (see
[land tactical provider](land-tactical-provider.md)).

## FL-22: Repeated starting-type counts

**FL-22 (not verified).** The current adapter assumes a selected starting tier retains every
row in authored order, including repeated unit types. Each row's live cap is
looked up by its resolved type: the first matching type in that selected tier
supplies the count for every occurrence. Thus rows `A,2`, `B,3`, `A,7` produce
three entries with caps 2, 3, 2. A first count of zero remains zero; a later
positive duplicate does not replace it. This is neither a sum nor last-value
replacement. The first nonempty-tier fallback remains WSL-11.

Reserve selection is independent and already uses its first matching type in
its selected reserve tier. A missing matching type supplies zero; a negative
first reserve remains unlimited. This assumption changes the load-time profiles used
by the existing hangar service, without changing service phases or deadlines.

## FL-24: Negative starting counts

**FL-24 (project choice, not verified).** A negative count in a `Starting_Spawned_Units_Tech_*`
row is read as 0 when the type loads, and a load note names the object, the tag and the authored
row. The entry stays in the list with a live cap of 0, so it launches nothing; its reserve is read
as authored but is never used. Other rows of the same hangar are not affected, and a negative
reserve count still means unlimited (FL-02). What the original does with a negative starting count
is not known. The simulation's own table check still refuses a negative count from any other source.
