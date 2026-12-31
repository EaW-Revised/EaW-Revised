<a id="space-battle-presentation-p2-17-80"></a>

<a id="space-battle-presentation-p2-17"></a>

# Space battle presentation

**BP-70:** A projectile's root `Space_Model_Name` may name a particle-system ALO instead
of a mesh ALO. It runs as an effect on the projectile's posed slot while armed,
with the normal model `Scale_Factor` applied to emission positions. Billboard
sizes remain authored: the size track and sampled variation use a separate dynamic
size multiplier, not the model transform (PS-28). The
static-bomb flight service preserves its position. Starting a countdown selects
the first animation without looping, with its starting frame adjusted to the
countdown when that animation exists; a root particle system has no skeleton
animation. Countdown expiry starts ordinary death presentation, applies the blast,
and removes the projectile. Its explosion is `Death_Explosions`, independent of
the contact/lifetime projectile particles; the remake retains its existing first
entry policy for death-explosion alternatives. Emit one death explosion per bomb,
not one per blast recipient. Evidence: debug build (countdown, static-bomb flight,
death initialization/effects and root emitter model handling), effective XML and
asset format; MD-06/R-ROT-01 retain the authored model transform.
The stock armed charge's particle track has width 20 and rotation 0.5 turns per
second. PS-29 supplies the turns-to-radians conversion and 256-bin rotation;
`Loop_Idle_Anim_00` does not animate a particle model without a skeleton. A root
model scale of 3 therefore must not triple that billboard width. Evidence:
debug build size/rotation readers and group transform, effective particle asset.

BP-70 extends to a live space unit whose root `Space_Model_Name` is a particle-system ALO
(for example a spawned healing-droid or storm object): the unit is drawn as that effect at
its own pose and `Scale_Factor`, exactly like the projectile case, and the emitter stops
when the unit retires or dies. The simulation's selection, targeting and hit rules are unchanged
(they read the object's XML as for any other unit); the viewer gives an effect-only unit no
pick volume, as for projectiles. The ability-created droid objects are the main case, and death
clones of such a unit draw nothing. The same model on a map-placed record keeps the map particle
route (object types other than a projectile or a live unit are unchanged). **Unverified for units:** the debug build evidence above is the
projectile root-model handler; a retail recording of a particle-root unit has not been taken,
so this is the least-visible reading of the same loader behaviour.


The spawned weaken projectile uses the no-contact terminal particle route
(WAD-07, WPJ-35): the debug build requests its authored
`Projectile_Lifetime_Detonation_Particle` before applying the weaken status.
`Antilles_Weaken_Enemy_Effect` names `Weaken_Enemy_Detonation_Effect` and no
`Death_Explosions`. The viewer's shared hero terminal consumer selects one
death explosion when authored, otherwise the lifetime detonation particle.
It emits exactly one effect at the spawned projectile's terminal position;
the ordinary expiry consumer does not emit a second copy for these spawns.
A death explosion that names a projectile, as the land remote bomb's does, has
no picture of its own: that projectile is created at the bomb and ends without
a contact, so its `Projectile_Lifetime_Detonation_Particle` is drawn (WPJ-35),
as for a mine (WLAB-70), and nothing when it names none.
Evidence: cached debug-build terminal advance and explicit explosion routes
in the projectile walk (WPJ-35, WAD-07), plus effective projectile XML.

## Applicability

What FoC draws for a space battle's shots, hits, shield hits and deaths, so the viewer can present
the authoritative tactical session (`--eawr-live-session`) the way the game does. Sources: the
FoC debug build `corruption/StarWarsI.exe` read in GhidrAssist (evidence IDs PB-01 to PB-22,
PB-30 to PB-35, PB-40 to PB-52 and PB-60 to PB-63, map private, `out/research`), retail FoC recordings on the rig
(RC-391-01, hardpoint breakoff debris; RC-427-01, shield light flash and ability shell), the public FoC shader source (`MeshShield.fx`, `Shield.fxh`), the model data
and the FoC XML (`PROJECTILES.XML`, `PARTICLES.XML`, `HARDPOINTS.XML`,
the space unit files and `GAMECONSTANTS.XML` of the pinned `corruption` megs). Nothing here is
simulation: the viewer reads the published `TacticalSnapshot` and never feeds back, so the
session's hashes are the same with or without it (UI-07).

## Interface

- The snapshot publishes the projectiles in flight after each tick (ascending ID) and the tick's
  combat events. A `projectile_hit` event carries in `outcome` how the hit was taken:
  `hit_outcome_shield_absorbed` or `hit_outcome_armor_reduced` (BP-12, BP-13). Neither changes
  state; they only pick the effect.
- Events fire on the first presented frame whose interpolation reaches their tick, oldest first.
- Particle effects run on the presentation tick (one 30 Hz sample per session tick), so a paced
  capture shows them at battle time.
- Colours are the stored 8-bit values / 255, as the particle adapters take them.

## Rules

### Projectiles

| ID | Rule |
|---|---|
| BP-01 | `Projectile_Custom_Render` 1 draws the projectile as a laser beam, 2 as a laser kite; any other value draws the model the battle domain names: `Space_Model_Name` in space, `Land_Model_Name` on land. The same rule covers the particle objects a projectile names for its hits and ends. Neither battle falls back to the other's name: an object without the battle's own name has no model there (debug build: the game mode selects the one name it loads). The name resolves like any model name (ANR-02 in asset-name-resolution.md), so one written without an extension finds its `.alo`. A beam or kite loads no model even when the type names one (`Proj_Ship_Medium_Laser_Cannon_Green` names `W_LASER_MEDIUMG.ALO` and draws a beam). PB-01. |
| BP-02 | Beams and kites lie along the projectile's axis from `B1 = -Projectile_Length/2` to `B2 = +Projectile_Length/2` on model Y, centred on the projectile. The axis runs **against** the flight: `B1` is the front end, `B2` the back. A projectile flies along its facing (its facing vector rotated onto +X, times its speed, each service), and every object's model transform carries the fixed +90 degree turn about Z (p1-effective-environment R-ROT-01, R-ROT-04), so the model nose is -Y and model +Y (`B2`) points backwards. For a kite this puts the long point behind the shot: the `p_particle_master.tga` glow cell (a round, centred blob) is centred on the projectile, so the short, thick end leads and the long, thin end trails, as the owner sees in FoC (2026-09-27). PB-02, PB-04, PB-14. |
| BP-03 | A kite samples `p_particle_master.tga`: an 8 x 8 atlas cell at `Projectile_Texture_Slot / 8`, corners (0,1), (0,0), (1,0), (1,1) of the cell, tinted by `Projectile_Laser_Color` (RGBA). PB-02, PB-03. |
| BP-04 | A kite is a camera-facing diamond around the projectile's position: two side points at plus and minus the screen-perpendicular times `w`, a point along the screen-projected axis `B1 -> B2` (towards `B2`, the trailing end) at `w` times the axis's across-view length (at least 1), and one towards `B1` (the leading end) at `w`; the cell's (0,0) corner is on the long trailing point and (1,1) on the short leading one. `w = Projectile_Width x (Laser_Kite_Z_Scale_Factor x z + 1)` with `z` the normalised view depth (depth minus near, over far minus near). PB-04. |
| BP-05 | Kites draw as additive quads, depth tested (less or equal), no depth write, no culling. PB-05. |
| BP-06 | A beam samples `W_Laser_Pill.tga`: a 4 x 4 atlas cell at `Projectile_Texture_Slot / 4`, white. PB-06, PB-09. |
| BP-07 | A beam is a six-point pill: a point beyond each end along the screen-projected axis at `w`, and two points at each end at plus and minus the screen-perpendicular times `w`; cell coordinates (1,0), (.5,0), (1,.5) at `B1` and (0,.5), (.5,1), (0,1) at `B2` (the laser runs along the cell's diagonal). `w = Projectile_Width x (Laser_Beam_Z_Scale_Factor x z + 1)`. PB-07, PB-08. |
| BP-08 | Beams draw as additive triangles with no culling; the depth test is skipped only by a debug switch with a steep camera, so the remake always tests depth. PB-09. |
| BP-09 | Projectiles are `HIDE_WHEN_FOGGED`. The remake shows a projectile while the local player sees its shooter or its target (U-02). |

**BP-06 sampling evidence (legacy EAWR-11056).** The red cell of the effective
`W_Laser_Pill.dds` has a peak red value of 239 at mip 4. At mip 5 all four
texels are (82, 16, 41). Blending the two concentrates the light in a brighter
centre. The beam batch uses bilinear filtering within the nearest mip as an
approximation to the measured profile. The precise retail sampler state is
unverified. The additive pass and [scene bloom](../rendering.md#bloom) already
apply to these triangles. There is no separate glow geometry in this model.

Lossless RGB captures of the original on Naboo at 1280 × 720, Highest, initial
land zoom, show the following medians for horizontal outgoing fire. Count the
connected pixels whose red channel rises by more than 15 of 255 above the
same terrain without the shot. This is a measurement threshold, not a shader
cutoff. Samples count frames of travel, including multiple views of a shot.

| Weapon | Samples | Visible length × width (px) | Area (px) | Peak red gain |
|---|---:|---:|---:|---:|
| Rebel trooper | 29 | 8 × 3 | 20 | 86 |
| T2-B | 61 | 8 × 3 | 20 | 92 |
| Rebel anti-vehicle turret | 25 | 28 × 7 | 146 | 187 |

### Hits

| ID | Rule |
|---|---|
| BP-10 | A hit the shield took whole spawns the projectile's `Projectile_Absorbed_By_Shields_Particle`, placed and faced by BP-17 to BP-19, then one of the target type's `Shield_Hit_Particles` at the same place and facing (BP-20). PB-10, PB-15. |
| BP-11 | Any other hit spawns `Projectile_Object_Armor_Reduced_Detonation_Particle` when the hull armor multiplier was at most 0.75 and the type names one, else `Projectile_Object_Detonation_Particle`, at the contact point. PB-10. |
| BP-12 | "The shield took it whole": the shield stage took at least the damage it was given (FoC's absorbed flag). In the remake: the absorbed amount is positive and not below the shield-scaled damage (space-damage DG-06). PB-11. |
| BP-13 | The armor multiplier is the one that scaled the damage reaching the hull stage; with nothing reaching it the multiplier counts as 1. PB-11. |

Projectile expiry follows WAD-04/07 in the [area-damage walk](walks/area-damage.md):
travel allowance, lifetime, target radius, exhausted rocket paths and explicit explosion
requests publish one terminal pose when no ordinary contact occurred. The viewer spawns
`Projectile_Lifetime_Detonation_Particle` at that pose. Particle absence does not prevent
area damage. Generic deletion and ordinary impacts do not produce this expiry effect.
The bounded presentation log retains the projectile ID, source weapon, original target
and terminal reason after snapshot history is discarded; the ID selects an ability or
Barrage look recorded at launch. These presentation events do not enter canonical snapshot
bytes. Visibility uses the existing BP-09 approximation. Sound creation remains WAD-07's
separate interface, and exact fog-cell visibility remains U-02.
<a id="shield-hits-415"></a>

### Shield hits

| ID | Rule |
|---|---|
| BP-17 | The shield-hit particle faces a direction. When the target's model has a SHIELD sub-object (the first sub-object named `SHIELD`, case ignored), it is the collision normal at the contact, turned round when it points along the projectile's velocity. Without one it is the projectile's velocity reversed and normalised. The four M2 ships (`RV_NEBULONB`, `RV_CORVETTE`, `EV_TartanCruiser`, `EV_ACCLAMATOR`) have a SHIELD mesh; the two level-1 stations (`RB_STATION_01`, `EB_STATION_01`) have none. This is the original's rule. The remake deliberately uses the reversed velocity for every target a projectile hits, so the particle faces the shooter ([DEV-58](deviations.md); asteroid hits follow WHZ-73); the contact point is unchanged (BP-19). PB-15, PB-17; model data. |
| BP-18 | The facing is built from the origin towards that direction: yaw `atan2(y, x)` in degrees in [0, 360) (0 when x and y are both 0), pitch the negated elevation (0 when z and x are both 0), roll 0. FoC then adds 90 degrees to the **pitch** (not the yaw), and the transform is Rz(yaw) Ry(pitch) Rx(0). The particle's local +Z therefore lies along the direction and its local +Y is horizontal. A particle with `Particle_Attach_To_Collision` (all three `Projectile_Shield_Absorb_*`) takes that transform at the contact as its offset from the hit bone, so no model turn applies. A free particle is placed like any object and gets the fixed +90 degree turn about its own +Z after the facing (R-ROT-01). PB-15, PB-16. |
| BP-19 | While a unit's shield is above zero and neither depleted nor in an ion storm, its SHIELD sub-object is collidable, so a projectile meets the shield mesh before the hull. The mesh test runs on each triangle of the projectile's frame step: it is two-sided, the nearest hit past the step's start wins, and the normal is the hit triangle's face normal as wound (the original's BP-17 turns it to face the shooter; the remake does not use it, [DEV-58](deviations.md)). The nearest hit among all collidable sub-objects gives the contact and the normal; the SHIELD mesh does not always enclose the hull (the Tartan's collidable `SHADOW` mesh reaches past its bubble). The remake's contact lies on the target type's collision box (space-damage DG-31). The viewer therefore casts the projectile's own frame step as FoC does: from the hit event's origin (the projectile's position at the start of the frame) along its flight (origin to contact), one frame step (the shot's `Max_Speed`) long. It uses the first triangle it meets among the target's collidable meshes and its SHIELD mesh, posed as the target is drawn that frame. A step that begins inside the SHIELD bubble therefore meets the bubble where the shot leaves it. When the step meets no triangle because the box stopped the shot first, the cast goes on from the same start past the whole mesh (`battle_effects.shield_hits.ahead`, against `in_step`); it never starts behind the step. The cast runs in the model's own space against triangles kept once per type (the segment is transformed, not the mesh; the 0.0001 determinant floor is rescaled so it still holds in world space), behind a bounding sphere and boxes over runs of 32 triangles (`shield_hits.casts`). The segment fraction of a hit lies in (0, 1): a surface exactly at either end of the step is not met. For a model without a SHIELD sub-object that only moves the particle. When the line meets no triangle, the particle stays at the event's contact and faces back along the flight (`battle_effects.shield_hits.mesh_missed`). Such a hit is one the box took and FoC's meshes would have let pass (about one in six in the duel). PB-17, PB-18. |
| BP-20 | A hit the shield took whole also spawns one entry of the target type's `Shield_Hit_Particles`, drawn with the synchronized random generator, at the same position and facing as BP-18. No M2 unit names any (only the cinematic capital ships and the land bombing-run units do), so M2 shows none; the viewer draws the entry BP-63 and BP-64 pick for a type that names some. PB-15, PB-62. |
| BP-21 | In the debug build, every hit whose damage the shield takes in part or whole (the shield stage's absorbed amount above zero; also any hit during an ion storm) starts a colour flash on the unit: the model's light scale RGB starts at `Shield_Flash_Scale` (1.0, 1.1, 1.25) and returns linearly to the normal scale over `Shield_Flash_Duration` (0.1 s); a new flash restarts a running one. The flash does not show or hide the SHIELD sub-object (BP-22). PB-19, PB-20. The owner sees no visible hull flash on retail shield hits (shield shell and hull-flash eye check), only the small shield ripple, so the viewer leaves the flash off by default. `--eawr-live-shield-flash on` (shield light flash and ability shell, shield shell and hull-flash eye check) starts it for each `projectile_hit` with `hit_outcome_shield_absorbed`, at the tick's start (as the hit's particles are born), as a per-instance light scale (`GodotRenderer::set_light_scale`, the `eawr_unit_light_scale` instance uniform) on the unit's own surfaces, multiplied into the bump-colorize and RSKIN adapters' LIGHT_SCALE.rgb terms (every M2 hull). A hit the shield takes only in part does not flash: the hit event carries only the whole-absorbed flag (fidelity list). The unit's hardpoints' attached models keep their own light scale (they are objects of their own; unverified). `live_session.shield_flashes` counts the flashes started. |

<a id="model-projectiles-and-hit-particles-456"></a>

### Model projectiles and hit particles

| ID | Rule |
|---|---|
| BP-60 | A projectile whose type is neither a beam nor a kite (BP-01) and names a model for the battle's domain is drawn as that model, like any object: at its position, turned by its facing triple (roll 0, pitch, yaw) through R-ROT-01 (Rz(yaw) Ry(pitch) Rz(+90), so the model's -Y nose points along the facing) at its `Scale_Factor`. Its model's particle proxies run as any object's (BP-40 admission), in space and on land: a land rocket's mesh is a few pixels wide, its flame and smoke are what the player sees. Of the M2 projectiles only `Proj_Ship_Concussion_Missile` is one: `W_concussion_missile.alo`, a `missile` mesh (`MeshGloss.fx`) and a `p_concussion` trail proxy, scale 1. The Acclamator's `HP_Acclamator_Weapon_FC` and both level-1 stations (`HP_Rebel_Station_One_CCM`, `HP_Empire_Station_One_00`) fire it. The proton torpedo is a kite (`Projectile_Custom_Render` 2) and loads no model. PB-01, PB-63; XML, model data. |
| BP-61 | A homing projectile faces its own yaw and pitch (space-damage MS-02 to MS-05; pitch positive downward), so a missile turns as it homes. Any other projectile flies along its facing (BP-02), so its step gives it: the yaw is the step's heading in [0, 360), the pitch its negated elevation. Remake rule between ticks, as for units: the position lies straight between the two ticks' positions, the yaw turns the short way and the pitch moves between the two (`presentation::live::interpolate_projectile`). |
| BP-62 | Project rule: the viewer prepares one recipe host per data-discovered model projectile type, then grows reusable slots in chunks for eligible visible IDs plus the one-frame quarantine. Mesh/material uploads and immutable clips are shared; each additional drawable piece owns an instance RID and, when skinned, a skeleton. A projectile keeps its slot for its flight; a newly freed slot stays hidden for one frame so its trail is detached before reuse. Historical catch-up samples keep the previous binding. Budget refusal and allocation failure preserve admitted visuals, report reason/bytes and retry still-eligible flights later; simulation never changes to fit presentation resources. The injectable shared byte-budget seam reports typed refusal when a limit is supplied; production currently uses an unbounded default until PF wires the cached residency/device limit. The missing probe is explicit and imposes no invented count or device limit. Failed growth retries at most once per 16 presented bind frames while admitted bindings continue unchanged. Current requested/assigned counts, peak requested demand, refusal attempts and unique denied flights are separate counters in `battle_effects.projectile_models`. CPU proxy payload is included in the renderer retained-payload report; driver overhead remains unmeasured. Model projectiles follow BP-09 visibility; hidden, muzzle-delayed and ended flights request no extra slots. Trails run in `UnitEmitters`; when a flight ends its proxies are detached: a system with `leave_particles` (every stock projectile proxy) stops emitting and its smoke stays in the air where the shot left it until it fades, one without the flag goes at once (D-03, D-04, PS-04). The drained trail no longer belongs to the slot, so the slot's next shot cannot move it; it is cut after 10 s at most. The original leaves the trail the same way (rig recordings of T4-B rockets and MPTL torpedoes, 2026-12-22 and 2026-12-23; space uses the same rule, not compared there). `unit_emitters.projectile_trails` counts them. `battle_effects.projectile_models_drawn` counts drawn frames and `populate.live_units.projectile_slots_drawn` counts composed slots. |
| BP-63 | A hit the shield did not take whole spawns, after its detonation particle (BP-11), one entry of the target type's `Damage_Hit_Particles` at the contact: the entry's index is a uniform draw in [0, n - 1] from the synchronized random generator. A hit the shield took whole spawns, after its absorb particle, one entry of `Shield_Hit_Particles`, drawn the same way, at the same place and facing (BP-20). Both tags are lists of object types; the remake reads every such tag of the type and splits each on commas. Each entry attaches to the hit bone when it sets `Particle_Attach_To_Collision`, as the detonation does. The contact mesh selects its bone; an absent mesh uses bone 0. The initial contact transform is retained relative to that bone, so later translation and rotation carry the effect without applying a second model turn or the owner's scale to the effect. The viewer retains that ownership for both hit lists, using the damaged hardpoint's contact mesh or the shield cast's contact mesh. Entries without the flag retain their initial world frame. No M2 unit type names either list. PB-60 to PB-62; debug build contact ownership reread; XML. |
| BP-64 | Remake rule: the viewer's draw for BP-63 never touches the simulation's random streams. It is a fixed 64-bit mix of the hit's projectile ID and the list (damage or shield), taken modulo the entry count (`presentation::live::hit_particle_pick`), so every run and viewer shows the same entry for the same projectile. The projectile is the one in flight at the end of the tick before the hit from the event's shooter and weapon whose position is the event's origin. When none matches (launched and spent within one tick, or that tick has left the snapshot history), a mix of the event's tick, shooter, weapon, target and origin stands in (`battle_effects.hit_picks.by_projectile`, `by_event`). FoC's draw also advances its synchronized stream; the remake's simulation does not model that draw, so a type that names these lists would shift FoC's later draws but not the remake's (fidelity list; none in M2). |
| BP-67 | A hardpoint's `Model_To_Attach` participates in the owner's emitter visibility switches: the debug build visits attached models recursively when showing or hiding an emitter type. Its proxy particle effects stand on the attached model's proxy bind frames, composed with the owner's `Attachment_Bone` bind frame and the live unit's pose. Attached effects follow the same engine, ability, fog and retirement rules as root-model effects (BP-41 to BP-45). Intact and damaged hardpoints retain their attached effects; destroying a hardpoint removes its attached model and its effects along with it (BP-30). Proxy identities include the attachment slot, so equal proxy names on separate hardpoints remain independent. The Underworld generator authors two visible proxies, `p_u_shieldgen_pulse` and `p_u_shieldgen`; these effects come from the attached model, rather than the root's shield behaviour. Evidence: authored hardpoint XML and models; debug build's recursive emitter visibility; owner playtest observation of the generator pulse. |
| BP-68 | Remake projection rule: a bolt's drawn long axis follows the perspective projection of its actual flight at the bolt's current, interpolated position. The camera-plane tangent is the flight direction minus the eye-to-bolt ray multiplied by the ratio of the flight's view-depth change to the bolt's view depth; normalize that tangent to draw the axis. Removing only the global camera-forward component can rotate or reverse apparent flight away from the screen centre. Preserve BP-04's across-view length, width, atlas, colour and head/tail shape, and the simulation's scattered step and facing (BP-02, BP-61). A radial or zero projected motion has no screen tangent; retain the existing fallback axis. Evidence: owner footage observation that bolt axes differ from frame displacement; numerical perspective contracts over 2,160 moving samples. The renderer reports a separate point-projection comparison of the drawn head/tail with the flight step, including reversed heads. |
| BP-66 (Y-wing ion-shot projectile presentation) | An ability shot is drawn as its own projectile type. While a Y-wing squadron's `ION_CANNON_SHOT` is on, each craft fires its team's `Projectile_Types_Override` (`Proj_Ion_Cannon_Medium_Laser_Blue`, the `pion_ioncannonshot.alo` model) instead of its hardpoint's projectile ([space abilities](space-abilities.md) AB-66), so that bolt flies, detonates and is absorbed with the override type's look (BP-01, BP-11, BP-60), never the craft's laser. Remake rule: the snapshot's projectile names only the shooter's weapon slot, so the live event log keeps each `weapon_fired` event that marks an ability shot (ordinary shots stay out of it) and the viewer takes it and gives the newest projectile of that shooter and weapon in the tick's snapshot the ability shot's look, for its flight and its hit. The report's `battle_effects` counts `ability_shots_fired` and `ability_shot_frames_drawn` by projectile type. |

<a id="shield-shell-427"></a>

### Shield shell

| ID | Rule |
|---|---|
| BP-22 | A unit's SHIELD sub-object (the first named `SHIELD`, case ignored, BP-17) is hidden by its ALO: the four M2 ships' SHIELD meshes carry the hidden flag. The game shows it only while the unit's `DEFEND` ability runs: turning the ability on or off sets the sub-object's code-hidden state to the ability's inverse, and a loaded game restores it the same way. Nothing else shows it: no hit, no shield strength and no faction reaches it (the shield behaviour only switches its collision, BP-19, and starts BP-21's flash). PB-20, PB-21; model data. |
| BP-23 | The SHIELD submesh draws with its authored material. On the Nebulon-B and the Acclamator that is `MeshShield.fx` t0/t0_p0: additive ONE/ONE, no depth write, depth test LESSEQUAL, no culling, no fog. Per vertex it forms three UV sets from the authored UV: Tex0 = BaseUVScale x UV, Tex1 = DistortUVScale x UV, Tex2 = WaveUVScale x UV, each scrolled along v by the effect clock times its own rate (BaseUVScrollRate, DistortUVScrollRate, WaveUVScrollRate). That is the one clock of all moving surfaces (S-36 of [shader-translation.md](shader-translation.md)): 0.03 s per admitted frame, so the shield stands still in a pause and follows the game speed. The diffuse is the vertex colour x saturate(N.z + EdgeBrightness) x Color (N the normal in the mesh's own space), saturated as a colour output. The bright side therefore belongs to the mesh and not to the ship: the Nebulon-B's shield mesh hangs on a bone that is turned by a quarter, so its dark side is the rear of the ship and not the underside. Per pixel it samples the distortion texture at Tex2 and the energy texel (BaseTexture) at Tex0 + 0.25 x distortion.rg. It then multiplies that texel by the wave texel sampled at Tex1 and by the diffuse. The source crosses the wave and distortion sets (WaveUVScale drives the distortion lookup); the viewer keeps that. Nebulon-B: Color (1, 1, 1, 1), EdgeBrightness 0.1, BaseUVScale 16, WaveUVScale 1, DistortUVScale 1, rates -0.15, -0.15 and -0.25, textures `shield_color.tga`, `NB_ShieldWave.tga`, `NB_ShieldRipple.tga`. The Acclamator's are the same except EdgeBrightness 0.5. The colour comes from the textures, so both factions' shells are the same blue. A shield or cloak shell casts no shadow, whatever effect a mod gives it: only a shadow mesh casts. The Corellian corvette's and the Tartan's SHIELD submeshes are `alDefault.fx`, and neither type has DEFEND. PB-22; shader source, model data. |
| BP-24 | Of the M2 types the Nebulon-B and the MC80 have `DEFEND` (`Expiration_Seconds` 15, `Recharge_Seconds` 60 on the Nebulon-B and 40 on the MC80, `Supports_Autofire`). The MC80's model names `MeshShield.fx` with the Nebulon-B's shield textures (model data; its shell parameters are not listed in BP-23). A retail rig recording (RC-427-01, fog off, Highest) of a Tartan firing at a Nebulon-B shows the shell at +10.1, +12.7, +19.8 and +22.2 s into the duels. It also shows it in a still with no shot in view. It does not show it at +0.5 s, before any hit, or at +29.4 s, after 15 s of DEFEND. What makes the game fire DEFEND on its own is unverified. The viewer composes the shell for every live unit whose type has `DEFEND` (`populate.live_units.shield_shells`) and shows it while `LivePose::defend_active` is set from the session's active DEFEND ability. `--eawr-live-defend on` also forces the flag on; the option defaults to off. The shell's clock is the one of BP-23. The shell is not part of a unit's pick box. |

BP-22 also applies to a hero's secondary ability and to purchased reinforcements. The
debug build switches the shell by ability kind and active state, without an ability-slot
or hero-type condition. `Home_One` authors `CONCENTRATE_FIRE` followed by `DEFEND`, and
`RV_HOMEONE.ALO` contains a `SHIELD` sub-object using `MeshShield.fx` and the three shield
textures listed in BP-23. Its two `Expiration_Seconds` entries resolve to the last value,
15 seconds; the existing ability loader already preserves that order. The viewer prepares
shell capability after creating arrival slots, so newly purchased heroes and ordinary
ships use BP-22 just like starting units. Placement previews do not compose a shell.

The remake shares FW-19 unit opacity across the hull, attachments and shield shell.
Explicit-alpha mesh shaders apply it after their authored alpha. Partially faded models
stop casting shadows, then restore the asset's original policy at full opacity; this is
a project presentation choice. The native fog recording does not establish shadow or
shield-shell fade ownership.

BP-69: A rigid model sub-object follows the visibility of its connected skeleton bone,
including the authored visibility in the bind pose and later animation visibility samples.
The debug build evaluates the base or animated pose before applying that visibility to
each sub-object. The Interdictor's additive `ss` mesh is authored visible, but its connected
`ss` bone is authored hidden. Its deploy clip makes that bone visible after the first frame;
its undeploy clip hides it at the final frame. An idle Interdictor therefore draws no `ss`
stripes. Ion-stun particles are independent (IS-09). The renderer retains the geometry and
collapses a hidden bone's rendered basis, then restores it when a visible sample arrives.
The live simulation does not yet drive the Interdictor's deployment abilities. Evidence:
debug-build pose/sub-object visibility, authored model and animation data, retail idle
and active missile-field stills, paired lit GTX idle captures, and a live ion-stunned
Interdictor capture. Retail gravity-well and ion-stun captures remain unverified; the gravity-well
emitter rule is sourced independently. Positive deploy samples restore the stripe mesh;
faction-symbol and construction-animation previews retain their visible geometry.

### Deaths

| ID | Rule |
|---|---|
| BP-14 | A destroyed unit spawns the selected wreck's `Death_Explosions` particle at its last facing and position plus the wreck's height adjustment (UA-17). The Nebulon-B wreck lists `Large_Explosion_Space`. An empty list leaves hardpoint bursts and model effects alone, as seen on the stock Star Destroyer and `Rebel_Star_Base_1`. A unit without a death clone uses its own list. In a Coruscant weapons test a corvette without a clone showed its blue ring. A Star Destroyer with that ring on the hull and an orange fireball on its wreck showed only the orange fireball alongside the hardpoint bursts. The scale change from 0.6 to 1.4 confirmed the switch. With a distinct effect on all ten hardpoints, the script counted nine bursts before death and eleven at death (last hit plus ten self-destructs, BP-37). It missed both visible `Death_Explosions` effects despite counting them when spawned directly. Use pictures to identify the opening fireball. |
| BP-15 | A destroyed hardpoint spawns its `Death_Explosion_Particles` at the hardpoint's point on the unit (space-hardpoints), as an object of its own: facing the unit's facing, at that particle type's own `Scale_Factor` (1.0 for `Large_Explosion_Space`), not the unit's. The Nebulon-B's weapon and engine hardpoints all name `Large_Explosion_Space`, the same explosion as the unit's own death. XML, PB-46. |
| BP-16 | A particle object lives `Particle_Lifetime_Frames` frames (30 for the large explosions); then its system detaches and its particles drain. XML. |

<a id="unit-emitters-engines-and-hardpoint-damage-394"></a>

### Unit emitters: engines and hardpoint damage

A space unit's model carries particle proxies (sub-objects that run a particle ALO on a bone).
FoC shows or hides them by two routes: the hardpoint states (PB-40, PB-41, the [hardpoint state
art](../asset-formats.md#hardpoint-state-art) study) and the model's emitter types, which are
proxy-name prefixes (PB-42). The remake runs them in `UnitEmitters`
(`apps/viewer/src/unit_emitters.cpp`).

| ID | Rule |
|---|---|
| BP-40 | Each admitted proxy of a unit the local player sees runs at its bone on the unit's drawn pose: the bone's bind frame composed with the unit's model transform, set every drawn frame. Particles already emitted keep their own world positions unless the particle system's translater links them to the emitter, so a moving emitter leaves its trail behind. A linked particle (the Emitter translater; every engine glow, as `pe_corvetteengines` and `pe_nebulonengines`) keeps its position in its emitter's frame: FoC's renderer places it with the emitter's transform as it is drawn, so it turns with the ship as well as moving with it and stays on its nozzle through a turn (FoC debug build, engine-glow attachment during turns). Its velocity stays a world vector: FoC's position update rotates an object-space acceleration by the emitter's current transform once, adds it to that world velocity, and turns the velocity into the emitter's frame only to move the position (FoC debug build, linked-particle moving frames). Admission is the static space map's (authored visibility, alternate and LOD tags, particle-system references). Remake rule for the moving frame; the admission is the attached plan's. |
| BP-41 | A hardpoint's damage emitters are the proxies on its `Damage_Particles` bone and below it. They are hidden when the unit is created and shown when the hardpoint is destroyed; there is no health-fraction trigger (a damaged hardpoint looks intact, space-hardpoints HD-04 / G-H5). They loop until the unit dies. On the Nebulon-B each destroyed weapon hardpoint starts one `p_hp_stardestroyer_damage` (smoke and fire) at its `HP_*_EmitDamage` bone, the destroyed engines two at `HP_E_EmitDamage`. A destroyed hardpoint whose type sets `Engine_Death_Hide_Engine_Particles` also hides the proxies below its `Engine_Particles` bone (no FoC XML sets it). PB-40, PB-41. |
| BP-42 | Engine emitters are the proxies whose names start with `pe` (compared case-insensitively over the prefix, in the model and its attached sub-models): the Nebulon-B's `pe_nebulonengines` on its `engines` bone, the Tartan's `pe_tartanengine_sml` and `pe_tartanengine_lrg`. Their particle systems are EnhancedMesh emitters: they emit from the surface of the first mesh on the proxy bone's parent (the Nebulon-B's `engines` mesh, the Tartan's `engines_small` and `engines_big`), bound as the static attached plan binds it, and that mesh's frame moves with the unit like the emitter's. The space locomotor shows them in every service while the unit's engines are online and hides them once the engines are permanently off-line (space-hardpoints HD-11: the last engine hardpoint destroyed). A destroyed Nebulon-B engine hardpoint therefore stops its engine particles and starts its two damage emitters, besides its `Large_Explosion_Space` (BP-15). PB-42, PB-44. |
| BP-43 | The emitter types FoC hides when it creates an object stay hidden: turbo engines (`pte`), power to weapons (`pptw`) and missile shield (`prs`; BP-72 corrects the earlier `pgw` label). The turbo engines replace the engine emitters while `TURBO` or `SPOILER_LOCK` runs, and `pptw` shows while `POWER_TO_WEAPONS` runs ([space abilities](space-abilities.md) AB-31, AB-32, space ability implementation (legacy EAWR-76)): the corvette's `PTE_Corvetteengines`. The Tartan's `Pte_tartanengine_sml` and `Pte_tartanengine_lrg` would show under `TURBO`, which its data does not give it. The other types keep their authored visibility until the code switches them. A proxy's authored hidden flag is the same code flag the type switch clears (debug build: the model loader sets it, the switch clears it by prefix), so an ion stun shows the Tartan's authored-hidden `pi_damage_elec_cap00` ([space damage](space-damage.md) IS-09); the remake does that for `pi`, `pptw` and `pte` when their modes run. The Tartan's and Acclamator's authored-hidden `pptw_ptwsa` therefore draw the power-to-weapons red flare while the ability is active; when it ends the emitter stops emitting and drains its existing particles (BP-48). The same code flag applies to every typed emitter, including the gravity-well (`pgw`) and missile-shield (`prs`) ones of the Interdictor Cruiser (BP-72, BP-73). PB-42, PB-43. |
| BP-72 | **Emitter type prefixes (Focumentation "Recognized particle prefixes" cross-check).** FoC's model emitter types are eight, each a proxy-name prefix compared case-insensitively over the prefix's length: engines `pe`, turbo engines `pte`, ion stun `pi`, gravity well `pgw`, sprint ability `pas`, power to weapons `pptw`, invulnerability `pem`, missile shield `prs`. So the wiki's list is right for those eight but also lists `buildup` and `charged`, which are not proxy prefixes (BP-74). Earlier text here and the viewer comment call `pgw` the missile-shield type; the debug build's type-to-prefix table says gravity well. Because the match is by prefix length, a proxy such as `pem_...` also matches the engine prefix `pe`: engine on/off switches the invulnerability proxy too. Stock proxies found by scanning effective FoC models (names only): `pe` 119, `pi` 114, `pptw` 20, `pte` 8, `prs` 4 (`prs_at-aa_fx` on the AT-AA and the field-generator structure, `prs_interdict_fx` on the Interdictor Cruiser and the Arc Hammer), `pas` 3 (`pas_sprint` on Chewbacca, Han Solo and a dark trooper), `pem` 3 (`pem_invulnerability` on the Millennium Falcon, three variants), `pgw` 1 (`pgw_grav_well` on the Interdictor Cruiser). The sampled `pi`, `pgw`, `prs`, `pas` and `pem` proxies are authored hidden (BP-43 covers `pte` and `pptw`). | Debug build F2171-E09, F2171-E10; stock models (proxy names only) | **Partial** in the remake: `apps/viewer/src/unit_emitters_prepare.cpp` retains hidden typed emitters, and `unit_emitters_frame.cpp` shows `pgw` for INTERDICT and `prs` for MISSILE_SHIELD, draining each at switch-off (BP-48). The prefix labels distinguish gravity well and missile shield. Sprint `pas` remains missing. | Interdictor emitter effects (legacy EAWR-2176) |
| BP-73 | **What shows each typed emitter.** Creation hides turbo, power to weapons and missile shield (BP-43). The gravity-well emitter (`pgw`) shows while the INTERDICT ability is active and hides when it ends; the missile-shield emitter (`prs`) shows while MISSILE_SHIELD is active and hides when it ends (the Interdictor Cruiser has both abilities; the activation halts the ship and, where the ability allows it, locks its movement); the invulnerability emitter (`pem`) follows INVULNERABILITY; the sprint emitter (`pas`) follows SPRINT; the power-to-weapons emitter also follows FULL_SALVO as well as POWER_TO_WEAPONS. Scripts can switch any type with the GameObject Lua call `Show_Emitter(type name, boolean)`; an unknown type name is a script error. A passive missile-shield structure (`Passive_Missile_Shield_Radius`) is registered with the projectile code and gets its missile-shield emitter shown in the object's post-load fixup; whether that fixup also runs for a freshly created field-generator structure was not traced (**unverified**, a runtime look at an `Empire_Defense...` field generator placed in a skirmish would settle it). | Debug build F2171-E11, F2171-E12, F2171-E13 | **Applied** for manual INTERDICT and MISSILE_SHIELD: active snapshot modes show pgw/prs and switch-off drains their particles (BP-48). **Missing** for SPRINT (land) and FULL_SALVO (the power-to-weapons flare), partly present for INVULNERABILITY (WHE-52) and POWER_TO_WEAPONS; passive structure post-load emission remains unverified. | (legacy EAWR-2176) |
| BP-74 | **Charge-state meshes.** `buildup` and `charged` (the wiki's other two "prefixes") are not emitter prefixes but exact sub-mesh names: in the object's post-load fixup a unit with special-ability data hides both when its blast charge counter is zero, shows `buildup` and hides `charged` when the counter is positive, and shows `charged` and hides `buildup` when it is negative. The only effective FoC model with either name is the Tyber Zann Krayt-class destroyer (Peacebringer), whose mesh list has `buildup` and `charged` and whose bones of the same names carry the proxies `p_weapon_buildup` and `p_weapon_charged` (names only; ordinary untyped proxies). That ship's BLAST ability (Peacebringer_Blast, 5 s charge-up, damage multiplier 5) is the user. WHE-35/36 and FC-62/63 settle the live charge and cleanup phases: activation shows buildup, completion shows charged, and the next admitted ability poll after spending the shot budget hides charged. The published presentation flag, rather than the generic recharge dial or remaining shot count, owns that last boundary (FD-55). | Debug build F2171-E14; stock models and XML | **Applied**: `space_populate_compose.cpp` uploads the exact charge meshes with their authored materials; `live_session_frame.cpp` and `space_populate.cpp` select them from the published BLAST phase. `unit_emitters_prepare.cpp` gates ordinary proxies on their charge mesh bones; switch-off drains existing particles under BP-48. Idle has neither mesh nor proxy; charging and charged show only their own mesh and proxy. The real-button GPU case covers idle, charging, charged and shot-budget cleanup. | (legacy EAWR-946) |
| BP-75 | **In_Background units (legacy EAWR-3935).** A unit whose type sets `In_Background` belongs to the game's background scene, one of four scenes the object manager keeps (background, then `In_Midground`, `In_Midforeground`, and the world scene for every other unit). The scenes share the one tactical camera. The debug build draws the background scene first with the clip range widened to 10 to 100000 and the object fade and rejection distances switched off, clears depth, then draws the midground and midforeground scenes with the same widening and last the world scene. The unit keeps its simulated position, orientation and `Scale_Factor` (3.0 for `Death_Star_II`): nothing places it relative to the camera, rescales it for distance or caps its size. Rig capture 2026-10-16 (Coruscant skirmish, script-spawned `Death_Star_II`, no fog): the unit stood at z -3100, 3100 below the ship plane (the start placement rule TSW-01 in galactic-space-entry.md: the target prop's map height plus 1200); in the default view only the sphere's top limb shows at the bottom edge, and the radar draws a large blip. Remake: the live unit is registered and drawn at its simulated pose and authored scale (map environment skips are for map placements only; a placed ship is never environment), and the report counts it in `populate.backdrop_ships`. Each planet or nebula of the map whose type sets `In_Background` writes and tests its depth times a very small factor, which lies behind everything of the world, so ships, shots and particles draw over it wherever they stand (Underworld M09: the Hypervelocity Gun's shots leave Carida's surface from inside the sphere; the stock demo map `Skirmish_Demo_Space`: the body of its planet reaches about 400 above the ships' plane). Its layers and overlapping planets keep their order, and the sky stays behind them. The sun of the sky lies in the same band, so a nearer planet covers it (legacy EAWR-13376). The effects attached to such an object, for example the haze round a planet, lie in its band as well: the planet covers the part behind it, the haze shows only round its edge, and the world shows over both. A battle draws them too, on the battle's clock (legacy EAWR-13548); a background object that a superweapon destroys takes its effects with it. An object whose idle clip moves it takes its effects along, in a battle and without one: each emitter follows its bone at the clip's frame of that moment (the smoke of the turning pieces of Alderaan). That holds for particles that test the depth; one whose data switches the test off is drawn over the planet, as in the original, but here also over the world. With the shader translator on, a translated planet takes the same factor on its clip depth. A card without a floating point depth buffer keeps the real depths. Not modelled: the live In_Background units (`Death_Star_II`, the Eclipse) keep their real depth, so they draw before every backdrop planet and hide a world ship behind them (at the TSW-01 height the sphere lies entirely below the ship plane); nor the separate background camera (the environment view draws everything with one camera whose far plane is the retail 100000 range (legacy EAWR-6447), or the tactical `Far_Clip` where a mod authors a larger one). Far placements (legacy EAWR-12654): the range is set, not merely raised, so a larger `Far_Clip` does not extend the background; it is a depth along the view axis from the camera. Mod maps place planets and moons 60000 to 117000 out. Remake: on a map with a background object more than 59604 out on one axis (`far_placement`) the view itself ends at 100000, so the planet is cut where the original cuts it. A planet- or nebula-material object of the world scene that far out is left out of the frame while its centre lies deeper than the nearer of `Object_Fade_End` and `Far_Clip` (`far_draw_end`, `beyond_draw_end`). Not modelled: the original fades a world object from `Object_Fade_Begin` on; on a map whose view ends at 100000 a world object beyond that is not drawn; world objects placed nearer are not ended by distance here. Evidence: debug build, rig capture, authored XML. |
| BP-76 | **A model projectile's emitters ride its idle clip.** Retail starts a created object's `Idle_Anim_00` when its model is created ([idle clip playback](../asset-formats.md#idle-clip-playback)), and a projectile is a created object. Where its model's clip moves a proxy bone, the proxy's emitter moves with it, so the particles it lays down follow the bone's path. The Krayt ion shot (`p_kraytdestoyer_presuperblast`) turns `Dummy01` 10 degrees a frame, and the three `p_krayt_prering3_backup2` emitters on its children, about 30 units off the axis, wind three tails around the flight. The Krayt damage shots' `p_proton_krayt` pair and the ion cannon shot's `p_ioncannon` pair orbit the same way, and the plasma turret shot's `p_protonshot01/02` sway about 10 units. The clip's clock is the projectile's age, and its playback follows the type's XML like any placed object's. Retail's random start frame is a hash of the type and the flight. | Stock models, clips and XML; idle clip rule | **Applied**: `space_populate_arrivals.cpp` reads the projectile type's playback; `unit_emitters_frame.cpp` (`pose_on_idle_clip`) moves the projectile's own emitters to their bones on the clip at every drawn pose, and BP-40 then places them. Attached models' emitters keep their bind frames. `unit_emitters_prepare.cpp` loads and binds the clips of the projectile slots with the other emitter assets (a type that first arrives mid-battle loads with its model, on its first shot), and the pose is sampled into one reused buffer. The report's `unit_emitters` lists `projectile_idle_clips`, `projectile_idle_poses` and `projectile_idle_failures`. | |
| BP-44 | A unit losing raw visibility keeps its already running emitters while its drawn ghost fades; they keep their full light (space-fog-presentation FW-32). Once fully hidden, or gone from the session, it runs no emitters: they stop at once and restart when it is drawn again. Remake rule (U-07) for the stop and the restart. |
| BP-45 | While the engines are online FoC sets the engine emitters' brightness to 0.2 + 0.8 x speed / maximum speed, clamped to 0..1, every service, immediately (a stopped ship 0.2, one at full speed 1); a temporarily disabled engine flickers between 0 and 0.2. The particle renderer multiplies every particle vertex's RGBA by the brightness (b, b, b, b) as it sets the particle up for drawing, so a ship at rest shows dim engine glows and a moving one full ones, as the owner's retail recordings of a Nebulon-B and a Corellian corvette show (2026-09-27). The remake applies it to the engine emitters (`unit_emitters.engine_brightness` reports it); the 0..0.2 flicker is not modelled (M2 has no temporarily disabled engines). PB-44, PB-45, PB-48. |
| BP-65 (ability audio and engine-boost fade) | **Engine boost fades out.** When the turbo swap ends (`TURBO` or `SPOILER_LOCK` switched off, AB-31) the turbo engine emitters (`pte`) are hidden and the normal ones (`pe`) show; the same swap runs the other way when the mode starts (**unverified** for the start direction and for fighters, whose engine glow drains when `SPOILER_LOCK` starts: only the corvette's switch-off was recorded, the rest follows from the same mechanism). A hidden engine emitter stops emitting, but the particles it already emitted are drawn until they are gone, whatever the particle system's leave-particles flag (the corvette's `pte` and `pe` systems clear it): after `TURBO` ends the big orange flame block gives way to the normal engine glow with a faint red trail of the old flame behind it for about a second (rig recording, still 1.2 s after the switch-off, 2026-09-29, retail image). Before this rule the flame vanished within three ticks. Only the swap drains: the engines going permanently off-line (BP-42) still stop their emitter at once (unverified, no recording); a ship that is not drawn stops at once (BP-44). A drain is released when it is empty, or after 10 s. The speed itself already ramps: AB-24. `unit_emitters.engine_drains` reports the started, finished and cut-short drains. Evidence: rig recording (stills); debug build for the drain of a hidden proxy (BP-48). The lifetime of the trail is the particle system's own; the recording gives only its look (**unverified**: its length to the frame). | rig recording; BP-48 |
| BP-46 | A hardpoint's `Model_To_Attach` proxies are not run (none of the M2 attachments has one). A death clone runs its own model's proxies (BP-47 to BP-50). One without a death clip stands in the model's rest pose and runs them there, as a new object does: no hardpoint holds its damage fires, and the types hidden at creation (BP-43), engines and ion stun stay hidden (a recording of the original with the Remake, a destroyed station: fires and smoke for over 100 s). Remake scope (fidelity list). |

**BP-77. Construction proxies (project rule).** A playtest reported missing dust during construction.
In the sampled turret and barracks assets the dust proxy is visible, but its bone starts hidden in the
bind pose. The `BUILD` clip shows that bone and hides it again near completion. The original game's
runtime rule for these effects remains unverified.

**BP-78. Attack clip proxies.** While a unit is posed by its attack clip (`SUPER_LASER`, or the tactical super weapon's attack), the model's particle proxies follow that clip's bone visibility and bone frames, as a death clone's and a construction's do. This runs the Eclipse's charge emitters and the Death Star's laser emitters, which sit on bones hidden outside the clip. When the clip hides a bone or ends, the emitter stops and its particles drain.

On land and space pads, the live child uses its drawn `BUILD` pose for root proxy visibility and
placement. Normal proxy flags, variant checks and particle budgets still apply. A hidden bone stops
emitting. Completion or cancellation also stops emission even if the final pose stays visible.
Residual particles drain at their last location while the pad remains visible. A fully fogged host
releases them. Land runs this owner only for construction models with a bound clip and for model
projectiles (BP-60).

Remake rule for unit emitters after a presentation stall (live engine and damage emitters; not FoC behaviour, FoC steps and
draws on one thread): a frame that reaches many ticks at once runs each 30 Hz sample it catches
up on at its own presented tick, as a paced frame would have. The ship's pose and visibility come
from the snapshots of that tick, and the hardpoint and engine states from its newer one. So a
hardpoint destroyed inside the stall starts its damage emitters at the tick its state changed,
they are aged from there, and a moving ship leaves its engine and smoke trail along its path.
The emitter clock starts like the battle effects' (at the first frame, or at the birth of the
oldest tick it reaches). The brightness (BP-45) is not replayed per sample: FoC and the remake
multiply it into the particles only when they are set up for drawing, so only the drawn frame's
value can be seen. A sample whose snapshots have left the history (64 ticks) has no known pose:
no ship runs emitters over it (least visible, as BP-44), and they start again at the oldest
sample the history holds, so a damage emitter born earlier is aged only from there
(`unit_emitters.unknown_samples`, `start_log`).

Remake rule for frames between samples (engine-glow attachment during turns): the emitters advance on the 30 Hz clock, but the
viewer draws faster. A frame due no sample draws every running unit emitter again at its own
drawn pose, camera and brightness without advancing it: the linked particles (BP-40) follow the
emitter to that frame, and the streams are built again (`EffectRegistry::present`,
`unit_emitters.presented_frames`, and per started emitter `start_log[].presented`). Before, such a frame showed the last sample's glow on a model already
posed one frame on, a jitter on every moving thruster. Death clone proxies, battle effects and
breakoff props still draw only on samples (fidelity list).

<a id="death-clone-emitters-421"></a>

### Death clone emitters

A death clone (unit-animation UA-07) is a model like any other: its proxies are sub-objects on its
bones, and its death clip moves and hides those bones. That is where a capital ship's burning
pieces come from; the wreck's `Death_Explosions` (BP-14) supplies the initial fireball when listed. The remake
runs them in `UnitEmitters` as well.

| ID | Rule |
|---|---|
| BP-47 | Every sub-object of a model, meshes and proxies alike, is given its bone's transform in the current animation pose each time the pose is evaluated, and is hidden while that bone is invisible in the pose (a skin reads its visibility bone). So a clone's proxies ride the pieces its death clip throws and share their visibility. PB-49. |
| BP-48 | A particle proxy whose host is hidden stops emitting; the particles already emitted live on (they drain), and the group keeps updating while it has visible particles. When the host shows again the group is reset and emits afresh. A group whose host is hidden and that has no particle left does not update at all, so a proxy hidden from the start (the explosion proxies, bind-hidden) emits nothing until its bone first shows. This is the V-03 to V-05 rule of particle-attachment-visibility, with the drain whatever the system's leave-particles flag; every M2 clone effect sets that flag anyway. Debug build PSE-01, PSE-02. |
| BP-49 | A proxy whose hidden flag is set in the ALO is created hidden and never shown; one whose name carries `_ALT`/`_LOD` follows the alternate and LOD selection. No M2 clone proxy has either. PB-52. |
| BP-50 | The M2 clones' proxies and their bone visibility in the `DIE_00` clips (30 fps; the clone model's data): the corvette's `rv_corvette_d` (86 frames) carries four `p_rebelsmokedeath` (smoke and fire) and one `p_debris01` (a fragment cloud), shown from frame 0 to the last frame their piece is visible (74, 80 and 83), and three `p_explosion_big00`, each shown only in that last frame of its piece. The Tartan's `ev_tartancruiser_d` (86 frames): four `p_imperial_midshipsmoke` and one `p_debris01` to frame 74 to 83, three `p_imperial_explosion_big00` in their pieces' last frames. The Nebulon-B's `rv_nebulonb_d` (152 frames): ten `p_rebelsmokedeath` and two `p_debris01` to frame 129 to 147, and `p_explosion_big00` in three of its pieces' last frames (a fourth is never shown). The Acclamator's `ev_acclamator_d` (151 frames): eight `p_imperial_midshipsmoke` and one `p_debris01` to frame 129 to 148, three `p_imperial_explosion_big00` shown from frame 129, 139 and 148 to the end. The stations' `rb_station_01_break` (1051 frames) and `eb_station_break_break_01` (1001 frames) run fire billows, electrical damage and chains of explosions over some 30 s and a huge explosion as each section goes. ALO/ALA data. |

Remake rules for death clone emitters (death-clone fire trails):

- Each proxy runs one `particles::AttachmentLifecycle` (reset policy, BP-48: a piece that shows
  again drops its old drain and starts afresh, animated death-clone emitters) at its bone's frame in the
  clone's drawn death pose (the clip frame and 0.5 s blend of UA-08) composed with the clone's
  model transform, one step per 30 Hz sample of the emitter clock, with the bone's visibility in
  that pose. A stall's catch-up samples pose the clone at each sample's own tick, as the unit
  emitters do, a clone that fades within the stall included: its ship is retired only after the
  frame's emitters ran the samples it still stood in (animated death-clone emitters).
- A hidden proxy's drain keeps reading its bone's frame (V-06).
- When the clone leaves (UA-08's fade, or its clip could not start), what still runs stops
  emitting and drains where it last stood; FoC's removal detaches the groups the same way
  (unverified for the clone; the stations are the only M2 clones that leave).
- A proxy whose system emits from a mesh (EnhancedMesh: the stations' fire billows, explosion
  chains and electrical damage) emits from the first mesh on its bone's parent, bound as the engine
  emitters bind theirs (BP-42), with that mesh posed by the clip like the proxy.
- The particle lifetimes are the renderer's (the V1 age randomizer is on the fidelity list, live engine and damage emitters),
  so the drains may last somewhat longer than FoC's.
- `unit_emitters.death_clones` reports the clones planned, the instances started and hidden per
  proxy, the proxies not run with the reason, and a start log.

<a id="death-debris-sprites-434"></a>

### Death debris sprites

The small pieces that fly off a dying unit are particles, not models. ALO and XML data; the cell
rule is from the FoC debug build (rendering.md, "V1 particle size and bump lighting").

| ID | Rule |
|---|---|
| BP-51 | Every small death piece of an M2 type is a billboard of `p_particle_master.tga`, an 8 x 8 atlas numbered row by row from the top left, with white vertex colour and alpha blending (selector 2): cell 5 (a cluster of hull fragments), cell 6 (a plate above a thin strut with limb-like struts, which reads as a tumbling figure from a distance), cell 7 (one hull chunk) and cell 13 (a lattice girder). No M2 death effect names another texture for them, and the atlas holds no crew figure. The clone smoke also sheds cell 4, a white branching crack drawn additively. |
| BP-52 | The sources, with full-width sizes: `p_debris01` (one per piece group on every capital clone, two on the Nebulon-B) bursts 20 of cell 5 and 15 of cell 6 at size 10 (spread 0.52), living 2 s and fading over the last 0.38. The `debre` emitters of the explosions burst cell 7 shrinking from their size to 0: `p_explosion_big00` (`Large_Explosion_Space`: the corvette's and Nebulon-B's death and their clones' piece explosions) 20 at size 10 for 4 s; `p_imperial_explosion_big00` (the Tartan's and Acclamator's clone pieces) the same; `p_explosion_empire_big00` (`Large_Explosion_Space_Empire`: the Tartan's and Acclamator's death) 6 of cell 7 and 6 of cell 13 at size 10 for 3 s. The clone smoke (`p_rebelsmokedeath`, `p_imperial_midshipsmoke`) emits 2 of cell 6 per second at size 15 for 3 s, and cell 4 sparks (the rebel ones 5 per second for 1.5 s, white to cyan-green to orange; the imperial ones 15 per second for 0.5 s, white to orange). |
| BP-53 | Stations: `Huge_Explosion_Space` (`p_explosion_huge00`) bursts 20 of cell 7 at size 10 and `Huge_Explosion_Space_Empire` (`p_explosion_empire_huge00`) 20 at size 15; the break clones' explosion chains add cell 7 at size 7 and cell 5 at size 11 (`p_explosion_chain`, `_chain4`, `_chain5_e`) or both at size 7 (`_chain3`, `_chain3_e`, `_chain_e`). Fighters: `Small_Explosion_Space` (X-wing, Y-wing; `p_explosion_small00`) bursts 15 of cell 7 at size 7 and `Small_Explosion_Space_Empire` (TIE interceptor; `p_explosion_empire_small00`) 20 at size 5, both for 1 s. |
| BP-54 | A particle's cell is the integer part of its UV track at its relative age; the `debre` tracks (7, then 2 at the end, mode 2) hold cell 7 all their life. So the sprites differ by faction and size class, not by ship: rebel capital deaths shed chunks and fragment clusters, imperial ones fewer chunks with girders, all with the same fragment art. |

The remake draws these emitters as the data gives them (ship-type death debris sprites compared texture, cell, size and
tint with the owner's corvette video and the tactical unit animation rig stills; they match).

<a id="breakoff-props-391"></a>

### Breakoff props

A hardpoint can throw a piece of the ship off when it is destroyed. The piece is an ordinary game
object with a debris behaviour, not a particle.

| ID | Rule |
|---|---|
| BP-30 | A destroyed hardpoint whose type names a `Death_Breakoff_Prop` creates one object of that type, owned by the neutral player, at the hardpoint's world position: the translation of its `Attachment_Bone` on the ship's current model, or of `Fire_Bone_A` when it has no attachment bone. This is the same point its `Death_Explosion_Particles` start at. The object takes the ship's facing triple. The hardpoint's model is removed in the same step (asset-formats, "Hardpoint state art"). The damage path always does this; the health-setting path that passes the suppress flag does not. PB-30, PB-31. |
| BP-31 | A `SpaceBehavior` `DEBRIS` object is serviced every logical frame. Each service adds `Debris_Movement_Vector` to its position in world axes (source units per frame, whatever its facing) and adds `Debris_Facing_Rotate_Vector` to its facing triple (x roll, y pitch, z yaw, in degrees). The facing is drawn by the R-ROT-01 transform (p1-effective-environment), so the piece tumbles about all three axes. PB-32, PB-33. |
| BP-32 | The lifetime is whole seconds. `Debris_Min_Lifetime_Seconds` and `Debris_Max_Lifetime_Seconds` are read as whole numbers. At creation a draw from the synchronized random generator in [min, max], both ends included, sets the expiry frame to the creation frame plus logical frames per second times the draw. With a maximum of 0 or less, or a draw below 1, the object never expires. PB-34, PB-35. |
| BP-38 | Loaded-breakoff scope audit: the existing viewer resolves each hardpoint's referenced `Death_Breakoff_Prop` through the shared catalog and reads both lifetime tags after requiring `DEBRIS` space behavior, a space model and an attachment point. A mod element label does not add a second lifetime reader. The whole-second lifetime consumer is BP-32; the remake's presentation-only event-keyed random choice and documented history/visibility limits remain distinct from the original synchronized object lifecycle. General map/live debris, missing-attachment fallback and the full signed-integer input domain are not qualified by this loaded-breakoff slice. Evidence: current source audit; BP-30/32; SG-CLS-01. |
| BP-33 | At creation a debris object that is not already dead attaches its `Debris_Attached_Particle` (for example `Space_Debris_Fire_Large`, `p_fire_big00.alo`) at its root bone, so the fire rides and turns with it. The fire's own `Particle_Lifetime_Frames` (3000) outlasts every M2 debris lifetime. PB-34. |
| BP-34 | When the expiry frame is reached, the debris service destroys the attached fire and applies 1,000,000 miscellaneous damage through the ordinary damage path. This kills the stock pieces, whose deaths choose one authored `Death_Explosions` alternative with a synchronized random draw. `Remove_Upon_Death` removes an object immediately only if its death clip cannot start and it is not spinning away; otherwise its death clip and persistence/fade govern removal (UA-08). Thus an arbitrary mod health value is not an unconditional expiry deletion. PB-33; debug build, debris expiry and common death initialization/effects. |
| BP-35 | M2 breakoff hardpoints (FoC XML). The Nebulon-B's four weapon hardpoints each throw their own turret piece (`Hardpoint_Breakoff_Nebulon_Weapon_FL`, `_FR`, `_BL`, `_BR`; the model is the hardpoint's `Model_To_Attach`; the pieces drift at plus or minus 0.2 sideways and -0.5 down per frame, 15 to 25 s). Its engines throw nothing. The Acclamator's FL, FR, FC, BL and BR weapons each throw a piece; its BC weapon, engines and fighter bay do not. The Rebel level-1 station throws pieces from its comm array, TBL and shield generator. The Empire level-1 station throws pieces from its comm array, CM, LC, TBL and shield generator. The Corellian corvette and the Tartan have no destroyable hardpoints. XML. |
| BP-37 | A killed unit self-destructs its hardpoints before its own death explosion, in `HardPoints` order (capital-combat WCC-71). Each destroyable hardpoint still standing at the kill is destroyed as a hit destroys it: its `Death_Explosion_Particles` (BP-15), its `Death_Explosion_SFXEvent` or else its breakoff prop type's death sound (BA-17), and its `Death_Breakoff_Prop` (BP-30); only the hardpoint-lost announcement (WCC-63) is left out. Each destroyable hardpoint already destroyed plays its `Death_Explosion_Particles` again, without a sound. Hardpoints that are not destroyable do nothing. Debug build WC-09, WC-10, WC-06. |
| BP-36 | Retail check: with Nebulon-B hardpoints destroyed one by one in FoC (stills fog off), burning turret pieces leave the ship and drift down and apart from it, still burning some 10 s after the last hardpoint died. The stills are too sparse to show a piece's end explosion (BP-34 rests on the debug build). RC-391-01. |

The remake currently retains breakoff props only in presentation. Its expiry path reads
`Death_Explosions` and shows the first alternative; it has no simulation health, damage-death
observation or authored removal/retained-death path. This existing expiry effect is partial
coverage, rather than evidence that `Tactical_Health` or `Remove_Upon_Death` is applied to a
breakoff body. Completing those paths requires authoritative debris lifecycle support.

Remake rules for breakoff props (not FoC behaviour):

- Death and hardpoint particles use the same yaw and bank roll as their breakoffs
  (BP-14/BP-15/BP-30). They take the death event's snapshot pose; a hull kill,
  including hardpoints hit in that kill tick, takes the last live snapshot
  (BP-37). Using the earlier interpolated draw for one effect and the event pose
  for the other would separate them on a turning ship. Particle axes omit the
  ship model's fixed quarter turn and scale; the particle keeps its own local +Z
  and scale. If the event pose is no longer available, particles retain the last
  visible pose, while breakoffs keep the missing-history rule below.
- The viewer draws each prop and never tells the simulation about it, so the session's hashes do
  not change. A prop spawns when the local player saw its ship at the tick of the hardpoint's
  death. It starts from that tick's snapshot pose. When that snapshot has left the history (a
  presentation stall longer than 64 ticks), what the player saw at that tick is unknown and no
  piece is thrown: the least visible choice, never a later frame's visibility (destroyed-hardpoint breakoff props). Its clock
  starts like the other events' (born at presented tick t - 1), and the pieces' effect clock
  starts at the first frame or at the birth of the oldest tick that frame reaches, as the
  battle effects' does. A fire or explosion whose particle lifetime is over by the frame that
  reaches its birth is not started (destroyed-hardpoint breakoff props).
- A frame that reaches many ticks at once handles their breakoff events oldest first; the pieces
  whose lifetime ran out before an event's birth end (with their explosions) before that event
  is handled (destroyed-hardpoint breakoff props).
- The lifetime draw is keyed on the event (unit, hardpoint, tick) instead of the synchronized
  random generator, so every run shows the same lifetime.
- The attachment point is the unit tables' attachment bone in its bind frame (the same point the
  hardpoint's explosion uses). FoC reads the bone on the current, possibly animated, pose.
- The fire is removed at once when its prop expires; the explosion covers the moment.
- If a hardpoint is repaired and destroyed again while its first piece still flies, the second
  piece is not shown.
- BP-37's self-destruct is derived by the viewer from the kill (`unit_destroyed`), so the
  session's events and hashes do not change. The kill tick's snapshot no longer lists the unit,
  so which hardpoints stood, and where the player saw the ship for its pieces, come from the
  tick before's snapshot. A hardpoint destroyed by a hit in the kill tick (its
  `hardpoint_destroyed` is in the same tick) has already thrown its piece and counts as
  destroyed. Without that snapshot, what stood is unknown and nothing more is shown. The
  explosions and sounds stand where the unit was last seen, like its own death explosion.

## Cases

| ID | Input | Expected |
|---|---|---|
| BP-C1 | A Nebulon-B front-left laser shot (`Proj_Ship_Turbolaser_Red`) in flight | one kite, width 5 before depth scaling, colour (238, 71, 54, 255)/255, cell (2, 0) of `p_particle_master.tga` |
| BP-C2 | A Tartan laser shot (`Proj_Ship_Medium_Laser_Cannon_Green`) in flight | one white beam of `W_Laser_Pill.tga` cell (3, 0), length 12; no model |
| BP-C3 | A Tartan shot hitting the Nebulon-B while its shield holds | `Projectile_Shield_Absorb_Medium` where the shot's line enters the Nebulon-B's SHIELD mesh, its local +Z back along the flight, towards the Tartan (DEV-58; the original: along that triangle's normal, turned towards the Tartan) |
| BP-C6 | A shot the Rebel station's shield takes whole | the absorb particle where the shot's line meets the station's collision meshes, its local +Z back along the flight, its local +Y horizontal |
| BP-C4 | The same shot once the shield is down (armor multiplier above 0.75) | `Medium_Damage_Space` at the contact |
| BP-C5 | The Tartan's hull reaches zero | `Large_Explosion_Space_Empire` at its last position, detaching after 30 frames |
| BP-C7 | A Nebulon-B in the live session, engines online | one `pe_nebulonengines` emitter at its `engines` bone, following the ship |
| BP-C8 | Its `HP_Nebulon_Weapon_FL` destroyed | `Large_Explosion_Space` at the hardpoint, then one `p_hp_stardestroyer_damage` looping at `HP_F-L_EmitDamage` |
| BP-C9 | Its `HP_Nebulon_Engines` destroyed | `pe_nebulonengines` stops; two `p_hp_stardestroyer_damage` loop at `HP_E_EmitDamage` |
| BP-C10 | A Tartan in the live session | `pe_tartanengine_sml` and `pe_tartanengine_lrg` run; its `Pte_` proxies do not |

## Event timing in the remake

The remake's presentation runs apart from the simulation thread, so one frame can reach several
ticks at once. These are remake rules, not FoC behaviour:

- An event of tick t is born at presented tick t - 1, the moment the frame starts moving towards
  t (as the death clones' clocks do); a frame that reaches several ticks ages each effect only by
  the 30 Hz samples after its own tick.
- A projectile hit is shown when the local player saw its target in the last frame the target
  was in the session, so the lethal hit, whose target leaves the session that tick, shows too.
  The impact stands at the contact point the hit event carries.
- The events come from the session's event log, kept apart from the snapshot history: after a
  presentation stall every hit and death still plays (FoC steps and presents on one thread, so a
  hitch there delays events rather than dropping them). The log keeps only what the view
  presents (projectile hits, hardpoint and unit destructions; not orders, acquisitions or shots)
  and is bounded twice: ten minutes of ticks and 16 MiB of records, counted as the record
  headers plus 40 bytes per destruction and 104 per hit on x64, so at worst 16 MiB plus the
  heap's per-block overhead (below 22 MiB) however many shots a battle fires. Should a bound
  drop ticks before a frame reached them, the gap is reported (`live_session.event_gaps`).
- Effects keep battle time, also when the session ran ahead of the first frame: the effect clock
  starts at the oldest event that frame reaches, each effect is born at its own tick and aged by
  the ticks since, and one whose lifetime is over by the frame that reaches its tick is skipped
  (`battle_effects.expired`) rather than spawned. A death after a stall shows at the unit's last
  drawn pose.

For close missile eye checks, `--eawr-live-follow-projectile <shooter unit ID>` follows the
first homing projectile that unit fires, using the same snapshot pair and BP-61 interpolation
as its model. The camera holds its last focus after impact; later volleys do not steal it.
Combine with `--eawr-live-follow <shooter unit ID>` to follow the launch platform until that
first projectile exists. This opt-in capture hook changes camera focus only, not flight,
homing, impact, visibility or simulation state.

## Unknowns

- U-01 (answered 2026-09-27): `B1 -> B2` points against the flight (BP-02), from the debug build
  and the owner's FoC play; the beam's pill is point-symmetric, so only the kite shows it.
- U-02: FoC hides a projectile by the fog at its own position; the remake has no fog grid in the
  live session (space-visibility, fidelity list) and uses the shooter's or target's visibility.
- U-03 (answered 2026-09-27, incoming-projectile shield-hit orientation): the rule for models with a SHIELD sub-object is BP-17 to BP-19. The
  M2 ships all have one; the earlier reading turned the facing's yaw by 90 degrees, but the debug
  build turns its pitch (BP-18).
- U-04: a debris object has `Tactical_Health` 100 and `Is_Decoration` No. Whether FoC's shots hit
  it, whether it blocks movement, and how fog hides it (it belongs to the neutral player) are
  unknown. The remake's pieces are presentation only and are shown while they fly (fidelity
  list).
- U-05: whether the fire destroyed at expiry vanishes at once or drains is not settled; the
  remake removes it (the explosion hides the moment).
- U-06 (answered 2026-09-27): the engine brightness (BP-45) reaches the particles in the renderer's
  per-particle set-up, which multiplies the vertex colour by it (PB-48), as the retail recordings show.
- U-07: what FoC does with a unit's running emitters when it dies (the death clone takes over) or
  when the fog hides it: the remake shares its drawn opacity during the ghost's fade, then
  stops them once fully hidden or removed (BP-44). Native fade ownership remains unverified.
- Not drawn yet: detonation and
  shield-absorb particles following their target (`Particle_Attach_To_Collision`),
  `Explosion_Jitter_Factor`, sounds.
- U-08 (shield light flash and ability shell): what makes the game fire a unit's `DEFEND` on its own (`Supports_Autofire`), and
  so when the shield shell shows in a real battle, is unverified. The viewer follows the session ability state, with an optional force-on override (BP-24).
- A hit the shield took only in part draws its detonation at the event's contact on the collision
  box. In FoC that contact is on the SHIELD mesh as well (BP-19), because the mesh is collidable
  whenever the shield is up.
- Hyperspace arrival is a 149-frame scripted locomotor move (hidden for its first 25 frames, 35
  for reinforcements, then flown in at the cinematic hyperspace distance per frame, faction arrival
  sound at frame 35; PB-13). It moves the unit, so it belongs to the simulation; skirmish has no
  battle-opening arrival. The campaign space battle's attacker has one, with its own gate, head start
  and show rule: [gc-arrival-camera.md](gc-arrival-camera.md) OA-01..OA-08, beside the camera that goes
  with it (SK-ARR-01..14).

### Effective presentation constants

BP-04 and BP-07 read `Laser_Kite_Z_Scale_Factor` and
`Laser_Beam_Z_Scale_Factor` from the effective VFS at effect preparation.
Zero gives a width factor of one at every depth. BP-01 accepts integer-valued
render selectors, including `01` and `1.0`.

BP-21 reads `Shield_Flash_Scale` and `Shield_Flash_Duration` when the live
view prepares. RGB components and duration must be finite and nonnegative;
a zero duration has no visible flash. The continuous light-scale interpolation
uses elapsed logical game seconds (TR-03), rather than converting the duration
to an integer frame deadline; TR-04's seconds-to-frames conversion therefore
does not apply to this presentation interpolation. U-822-01: the exact debug-build flash-expiry rounding at fractional frames
remains unverified; a later targeted debug-build query must settle it before
changing continuous interpolation to a rounded frame countdown.

Missing or invalid values produce a diagnostic and use the stock fallback
(beam 8, kite 1.2, flash RGB 1/1.1/1.25, duration 0.1 seconds).
`live_session_effect_emitter_cases.py::test_effective_constants_change_drawn_width_and_flash` perturbs each value in a scratch effective
VFS and measures drawn widths, applied flash scales and active flash samples.
The data contracts cover zero scales, numeric selectors and invalid inputs.

Depth-definition recheck: debug-build camera arithmetic transforms the point by
the view matrix's third row, negates that signed view Z, then subtracts near
and divides by far minus near. Both laser geometries use this linear value
(BP-04/BP-07); projected depth-buffer Z is a different quantity. The live
capture identity includes actual render clip planes and eye/target positions.
The project-authored live default distance is 1200; the effective stock
Space_Mode default is 1000. The tactical XML uses near 10, far 7000 and maximum
distance 1900. The live space renderer widens far to 100000 for sky and backdrop geometry (legacy EAWR-6447), 60000 before;
the constants GPU audit found that widened camera also reached laser depth scaling.
The handoff below corrects it. Both camera distance and the clip planes used
for laser depth must be matched for a visual comparison.

### Tactical clips for laser depth

BP-04/BP-07 normalize linear camera view depth using the tactical camera's
Near_Clip and Far_Clip. The space sky renderer widens its far clip to 100000 so
sky and backdrop geometry remains visible; that render extension must not enter the laser
width term. Live laser geometry receives the drawn camera pose with the
effective Space_Mode clip planes (stock 10/7000), including validated camera
overrides. The render camera retains its sky clip.

The effects report records the clip planes and first drawn beam/kite depth,
factor and world half width. The covering renderer case compares stock clips
with a private 60000 Far_Clip override reproducing the former scaling at
distances 1000/1500/1900, holding the combat replay and pose fixed.

Other effects audit: terminal impact admission tests the supplied render
frustum, including its far clip. Its retail clip authority remains unverified,
so this fix preserves that admission. Particle camera frames use eye, target
and up only; particle lifetimes and fog fades use their clocks, not clip planes.

### Depth range handed to Godot (EAWR-RENDER-0009)

A tactical camera's Near_Clip and Far_Clip are authored data and the original takes them as they are (only near > 0 and
far > near are asserted; no clamp). Thrawn's Revenge authors near 1 and far 600000000 for Space_Mode (6000000 for Unlocked).
The original builds its projection from the same float32 terms as Godot ((far + near) / (far - near) and
2 * far * near / (far - near)); beyond a far / near of about 1.6e7 both round to 1 and 2, so the projection has no usable far
plane and the original draws without a far limit. In Godot the same collapse gives the far frustum plane a zero normal, the
light culler rejects the camera on every frame and the scene draws grey. The renderer therefore ends the Godot camera's
frustum at near x 4e6 (`godot_far_plane`, `max_depth_ratio`). The authored near plane and the authored constants (laser depth,
picking, the minimap) are untouched, and ranges within the ratio (stock 10/7000, 1/15000, 1/60000, 1/450000, 1/2000000) pass unchanged.
One `EAWR-RENDER-0009` warning per renderer names the authored and the clamped values. At 4e6 the far-plane normal is 5e-7
(four float32 steps), so the plane sits within about 12 percent of where it is asked; the live space sky ends at 95000.

