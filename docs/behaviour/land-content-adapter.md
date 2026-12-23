# Authored land content bindings

The skirmish boundary's `build_land_bindings` converts loaded land unit tables into
`LandSessionContent` and L1 movement masks. `build_land_start` has an authored
overload using that boundary, alongside its explicit-binding test interface.
No tactical simulation code calls the unit loader. Space never runs the adapter
or appends its output to content identity.

| Input | Application | Source |
|---|---|---|
| `Max_Speed`, `Object_Max_Speed_Multiplier_Land` | Member and team maximum speed, multiplied by the domain-selected scalar and 30 logical frames per second. For land containers, the instance cap is the minimum of type cap and successfully created member base speeds before this common multiplier. Raw team data stays intact. | BF-2 domain selection; LC-06/14; shared MV-01 units |
| `OverrideAcceleration`, `OverrideDeceleration` | Separate physical rates, multiplied by the same scalar and the square of the logical frame rate. An absent or negative override uses raw maximum speed. A transition walker with a usable start clip derives acceleration from that clip instead. | MV-01 shared accessor fallback; LR3-14; LR13-23/25; LSL-09 |
| `Max_Rate_Of_Turn` | Degrees per frame become turns per second after the speed scalar and logical frame rate, then division by 360. Absent is the type default 2.3; zero never turns. | Shared MV-01 units; LR13-23; LSL-02/03 |
| `Custom_Soft_Footprint_Radius`, `Land_Model_Name`, `Scale_Factor` | A positive authored custom radius, or otherwise the maximum collision-bound XY half extent, multiplied by the scale's magnitude (absent scale 1.0). Missing model geometry with no positive radius refuses the binding. This supplies WLPA-06/14's soft footprint, not a guessed unit-class radius. | WLPA-06/14; shared AV-05 geometry; LSL-02/04/10 |
| `Min_Speed_Fraction_For_Turn`, `Close_Enough_Angle_For_Move_Start` | The fraction is carried clamped to 0..1 (absent or negative: 0, never stop to turn); the angle is degrees over 360 as turns, and an absent or non-positive value is the game constant, stock 180 degrees (hard-coded: the constants file is not read yet). Land movement reads both (WLPA-90/91). | WLPA-90/91 |
| `FormationSpacing` | Absent spacing contributes zero additional spacing. Member hard extents remain in landing slots; absent hard geometry retains a named refusal instead of borrowing the soft radius; the first member's spacing is kept separately from team-type and per-member spacing. Session placement applies the code factor 20 once. | LC-79/80; WLPA-24/27 |
| `MovementClass`, `MovementClassType/*` | Memberships are loaded from the engine's movement-class table through the VFS winner. Each named admitted passability resolves through the explicit raw-bit input; their union is the class mask. Member aliases differing only in case retain exact lookup names. | WLPA-01..11 |
| `UnitCollisionClass` | The authored name decodes against the engine-fixed set of eleven class names (absent = None; an unknown name refuses the member). The decoded class is copied onto the member locomotion profile, and its ordering rank still resolves through an explicit independent input and is copied into the live member. It never supplies terrain bits. | WLPA-35, WLPA-73..75; LR3-10 |
| `Walk_Transition`, `Movement_Animation_Speed`, the `MOVESTART` clip | Selects the live member's start/stop transition mode. The loader reads the member model's first `MOVESTART` clip (frame count, frame rate); the adapter turns it into the profile's start animation duration in whole logical frames (frame count minus 2 frames at the clip rate times `Max_Speed / Movement_Animation_Speed`, rounded up, one short), so the state changes to moving when the clip is almost finished. A walker accelerates during the clip as described in [land local movement](land-local-movement.md). Models with an authored stride and end clips use the saved stop clock. Other profiles retain their external stop gate. | LR13-17/18 |

These rules reuse the cited behaviour and research rows; they do not establish a
new retail timing or raw enum assignment. The engine table path is a schema
entry point, like the category and property enum files. Class names, membership
lists, companies and members come from data, including mod data.

Every value the retail parser accepts for a locomotion, company, team or static
geometry tag binds (loader-strictness-land.md, LSL-P1..13): absent values take
the type defaults, zero speeds are immobile members, non-positive custom
footprints use the model bounds and huge values saturate. The combat and
targeting rows of a land body are not covered yet (that note's Open section). Missing model geometry
without an authored replacement still returns the motion diagnostic with the
object and tag named. There are no unit-name exceptions. The land-only table record includes authored locomotion
and memberships. The adapter identity also includes resolved physical profiles,
raw-bit gates, collision ordering actually used, contact settings and occupations.

### Ordinary member clearance (legacy EAWR-10877)

The effective land or shared behaviour list selects the first locomotor. On a
multiple-locomotor type it must also match the declared primary to supply
ordinary clearance. A jump's secondary offset and a landing transport's pose
have separate consumers. The loader preserves an explicit zero in land content
identity. Absent and nonpositive values leave the member on the terrain.

- LR6-15. An ordinary `FLYING_LOCOMOTOR` member uses positive `Hover_Offset`
  above the current terrain sample, with active water as a floor on the result.
  This implements one component of the [flight height calculation](../research/land/R6-air-over-land.md).
  Prediction, obstacle avoidance, pitch limits and no-path recovery remain open.
- LR13-13. A raised `WALK_LOCOMOTOR` member uses positive `Hover_Height`.
  [LR13-12/13](../research/land/R13-land-locomotion-animation.md) put the water
  floor **before** the addition, only when the movement class admits Water.
- LR13-12. Positive scaled `Overall_Length` and `Overall_Width` independently enable pitch and roll.
  Opposite samples follow the heading and lateral axes. The physical root gains one fifth
  of the absolute longitudinal rise before hover clearance. No temporal filter or angle
  cap was observed in the ground query. Blocked arms use the project segment test
  and a fixed-point search for the last admitted reach, an approximation at cell edges.
  The viewer consumes the resulting physical transform. No per-foot solver is implied.
- LR8-08. [Transport preparation](../research/land/R8-garrison-edge-cases.md)
  requests downward hover for loading and unloading. The project keeps a
  `GARRISON_HOVER` host and boarding members grounded from admission through
  the transfer commit. A carried squad alone allows raised hover. The exact
  rise and descent transitions remain open.

Creation and each partitioned movement publication set the physical member's
world Z before combat and presentation. Command wrappers, path slots and
reinforcement admission remain on the ground. Heights are world units and
do not use model scale or the land speed multiplier.

An elevated member can animate while its world position stays fixed. The
stock HTT and Lancet use walking hover. Their first idle clips translate and
rotate a hull bone. Both declare `IDLE`, so [idle playback](../asset-formats.md#idle-clip-playback)
restarts the finished clip even with `Loop_Idle_Anim_00` off. The viewer keeps
this clock when a missing movement clip falls back to idle.

The stock Snowspeeder has no corresponding idle clip. Its idle motion is
movement (legacy EAWR-10877):

- LR6-21. A `FLYING_LOCOMOTOR` member whose move has ended (arrival or Stop) keeps
  flying at `Min_Speed`, turning at `Max_Rate_Of_Turn`, around its place in the
  squad. Beyond a keyed radius (45 to 85 world units) it turns toward that point,
  at a keyed offset of up to 50 degrees; inside it flies straight. Both values
  are redrawn every 128 logical frames. The draw uses only the object identity
  and the movement tick, so checkpoints need no new field.
- A member that has had no order stays where it arrived, on the ground. From
  its first order it climbs to its LR6-15 height, at most 0.75 world units a
  frame and easing in over 44 frames, and stays airborne.
- LR6-22. The viewer banks a flyer into its turns: five degrees per degree
  turned in a frame, up to `Bank_Turn_Angle`, changing by at most
  `Max_Rate_Of_Roll`. The factor is the strike aircraft's (LR6-09) and the
  direction the space ships' (BK-02); the recording shows a modest bank but
  settles neither. The bank does not move the simulation.
- LR6-18. A flyer with a living attack target in its squad's reach runs at it
  instead of loitering: it turns toward the target, holds its heading inside
  0.3 x `Strafe_Distance` (300 when omitted) plus the target's soft radius, and
  turns back once past. Not covered: the climb by `Prepare_Strafe_Height`, the
  speed of the run (ours keeps `Min_Speed`) and a target out of reach, which
  stays retained as for other land squads.
- SND-46. The original locomotor starts `SFXEvent_Ambient_Moving` on a new path,
  independently of the periodic moving service. In a Naboo recording a single
  speeder played both authored fly-by samples repeatedly as it turned back
  toward its destination, even after arrival. The other two remained grounded.
  The viewer uses the start of a move and each turn through 90 degrees from
  the incoming course in LR6-21 flight as the corresponding leg starts. This is
  an approximation because our loiter has no discrete path trackers. Each
  event follows the craft with its own 3D settings. The ambient timer still
  requires movement remaining on an order.
- The loiter radius and offset and the climb are fits to one recording, not the
  original's rule. The altitude forecast and formation members of a generic
  team are not covered.

Explicit circling (LR6-20) and strike path-end
removal (LR6-11) have separate admission rules.

Session creation measures WLPA-30's ideal rear extent from member slots in the
formation's local forward axis (`max(0, -slot.x)`). Slots remain fixed after
creation, so turning rotates the same ideal box; checkpoint state carries the
measured extent. Formation-wide clearance at obstacle corners remains unverified:
the static-occupancy route proof uses a single-member squad, while the wider
formation's terrain-contact stall remains a named unresolved case.

## Explicit inputs and remaining behaviour

- **Unverified passability bits (R2/R3):** `unverified_passability_bits` must supply
  unique named single bits, including Clear. Enum order and the walk's example
  class table are never used to invent raw map bits. Installed adapter tests use
  explicit test assignments; they prove wiring and deterministic starts, not the
  unresolved retail bit assignment.
- **Collision ordering:** the caller supplies named ordering values separately
  from terrain masks. The adapter preserves the authored collision name and
  refuses an unbound name; numeric enum qualification remains external.
- **Animation completion (LR13-17..21):** start/stop/turn/deployment completion,
  stop points and attack movement admission remain `LandMotionGates` inputs.
  `Stopped_Rate_Of_Turn`, `Has_Pre_Turn_Anim` and authored hard XY extents are
  retained in the company data for the later state-dependent geometry/animation
  adapter. They do not replace the ordinary turn rate or current soft footprint.
- **Contact timing and capacity:** contact settings, caller-supplied static occupations, map
  bounds and last-known player capacities stay explicit validated inputs. This
  adapter does not invent service timing or a lobby.
- **R9 gate witnesses:** 100/120/140 are measured prop-centre distances at a
  20-unit test resolution (LR9-03/04), with unknown clear distance between prop
  footprints. They are validation witnesses, not per-class radius minima. No
  stock class threshold or unit-name table is embedded here.

Every loaded stock company is attempted individually by the installed test and
produces either a binding or a printed named refusal. Authored 1v1 and 4v4 starts
run 300 move ticks with equality on 1/2/4/8 workers and reversed partitions.
Walk-transition units start through the `MOVESTART` clip clock of the movement (docs/behaviour/land-local-movement.md);
the stop transition still requires a live gate producer, and this content-loading test does not fabricate clip completion.

## Static scene roots

`read_land_start_inputs` decodes a land-only `static_tables` sidecar from every
nonmarker scene type and every pre-built marker candidate. It follows variant
inheritance and `Obstacle_Proxy_Type` references through the catalog. The authored
start overload merges that sidecar with the company tables. Explicit-binding
callers may use `load_land_static_tables` and `build_land_static_binding` directly.
Space neither loads this sidecar nor encodes its records.

An attached `LAND_OBSTACLE` in effective `Behavior` or `LandBehavior` selects the
ordinary static producer across XML classes (WLPA-66). The geometry-selected
object is `Obstacle_Proxy_Type` when present; primary behavior contributions
remain those of the original occupying object.

The sidecar uses the existing ALO decoder and bind frames to retain the selected
model's XYZ collision bounds and collision triangles. Each absent or zero
`Obstacle_Width`, `Obstacle_Height`, `Obstacle_X_Offset` and `Obstacle_Y_Offset`
independently falls back to WLPA-61: width `2*abs(Y)*S`, height `2*abs(X)*S`,
offsets `-abs(Y)*S` and `-abs(X)*S`. Z extent is `abs(Z)*S`. These use half
extents; an off-centre box does not shift the accessor result. Nonzero authored
fields pass through without another scale multiplication. Missing model geometry
produces zero dimensions; zero and negative dimensions have an empty raster (LSL-08).

`Fine_Tune_Occupied_Passability` defaults true. Each raster sample requires a
vertical collision-triangle hit between world Z -1000 and +1000; false selects
rectangle samples. Empty geometry is never filled as a bounding rectangle.
When the selected geometry omits `Scale_Factor`, the binding uses the caller's
explicit scale if supplied, otherwise the object type default of 1.0 (LSL-02).
An authored zero or negative scale sizes the geometry by its magnitude (LSL-10).
Proxy collision uses its selected model and scale with the original instance
pose; the refined route requires the original model. Dropped map roll/pitch
remains a named transform gate. Combined-object world geometry and live
ownership/destruction invalidation remain separate producers.

Raster axes start at zero, advance by 10, and remain strictly below each extent
(WLPA-65). Samples rotate and translate by the instance pose. Cells are deduplicated
per instance; the water test excludes only when water plus 5 exceeds ground plus
Z extent, preserving equality (WLPA-09).

Primary passability is the union of attached behavior defaults: ordinary None,
obstacle Obstacle, wall EmpireWall. A non-None `OverridePassability` replaces
each default before union. `SecondaryOccupationPassability` remains independent.
The caller still qualifies raw enum bits through `unverified_passability_bits`;
`LandStaticGate::primary_passability` is an explicit raw Obstacle-bit input for
callers whose named enum qualification is incomplete. It supplies no geometry,
refinement or endpoint witness.

The installed audit prints each stock scene type as bound, census-only or a named
refusal. The earlier authored-only audit bound two Alderaan types and one Dantooine
type; absent width was the dominant refusal. Current receipts record the
model-backed counts and retain raw-bit qualification as an explicit test input.

Companies resolve only their own `Create_Team_Type`, with schema type `Team` as
the fallback (LC-81). Member references never substitute for that choice. The
generic `TEAM_LOCOMOTOR` passes the path and start request to eligible member
locomotors (LC-83) (legacy EAWR-4871). Members use their own motion profiles without
a container speed cap. The raw team type default 0.25 sets no common movement
rate. The installed `land_start_stock_maps` audit recorded 162 valid bindings
and 17 refusals (legacy EAWR-4812). It explicitly checks five generic teams for
admission without a container speed cap. The refusals covered 15 transport-only
entries, one unique-ground creation and one missing locomotor (LC-84).

After ownership/removal and pre-built placement, admitted static roots retain
their entity, type, owner and exact pose. All their occupations commit before
company placement, so L4 search and L5 motion see them at initialization. They
are absent from movable squads and reject movement commands. Company expansion
keeps its existing path. Bound profiles, gates, static records and rasterized
occupations participate in land content identity.

Section 18 remains version 1: its existing occupancy snapshot stores static
occupations. Static roster and poses rederive from setup and immutable content;
restore checks their identity, pose and exact occupation rather than adding
bytes. Replay reconstructs the same initial roots and occupations. Synthetic
contracts cover a custom prop, model fallbacks, strict endpoints and triangle refinement, an ordered squad
detouring around a structure, and checkpoint/replay equality. Installed starts
audit named bound/gated/census-only/refused types on the 1v1 Alderaan and 4v4
Dantooine maps, then compare 300 move ticks on 1/2/4/8 workers and reversed
partitions. Raw-bit test assignments remain labelled as such in the audit.

The land-only unit identity tail uses format 2 for model geometry and team roles.
Space encoding and its installed identity pin are unchanged.
