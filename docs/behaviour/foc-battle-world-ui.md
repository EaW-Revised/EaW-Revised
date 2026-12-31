<a id="foc-battle-ui-in-the-world-selection-circles-bars-squadron-icons-hardpoint-reticles-424"></a>

# FoC battle UI in the world: selection circles, bars, squadron icons, hardpoint reticles (battle world UI and squadron selection)

## Applicability

The Forces of Corruption tactical space battle on the pinned FoC build: what FoC draws over and
under the units in the world for the local player, on top of the selection and orders of
[foc-battle-selection.md](foc-battle-selection.md). Every rule was read in the FoC debug build
(its selection, command bar, bar, team and reticle code) unless it is marked as project policy or owner; numbers and art are from the FoC `GameConstants.xml`,
`Factions.xml`, `ShadowBlobMaterials.xml`, `CommandBarComponents.xml`, the unit files and the
`MT_CommandBar` atlas. The owner's footage (out/original/owner, issue-311 fleet move, issue-394
Acclamator) shows the retail look. The remake implements this in `presentation/ui/world_ui.hpp`
and the viewer's `WorldUiView`.

## Interface

Input: the local player's selection (squadrons as their team container), the unit or craft under
the pointer, the snapshot's hull, shield and hardpoint health, the camera. Output: drawn only.
Nothing here reaches the simulation.

## Selection circle

- WU-01. A selected unit the local player owns lies on a flat blob of the faction's
  `Space_Mode_Selection_Blob_Material_Name` material (`Selection_Rebel_Space`: the ring
  `i_selection_rebel`, `Selection_Empire_Space`: `i_selection_empire`, both green rings), tinted by
  the faction's `Selection_Blob_RGBA` (green for every FoC faction but the Hutts). In a networked
  game FoC tints it by the player's colour instead (debug build); the owner's skirmish
  footage shows green rings, so the skirmish uses the faction colour.
- WU-01g (debug build; GSM-01..04). The faction's
  `Space_Mode_Garrison_Selection_Blob_Material_Name` is resolved and cached for
  a garrison or indigenous selection, but the space material reader returns the
  ordinary faction selection handle in both branches. The caller renders only
  that returned handle, so this authored garrison material does not choose the
  visible space ring. This is an original return bug, not an unread field. If
  the ordinary handle has not yet been resolved, this path can return no handle
  and the caller creates no blob. A per-type material override precedes faction
  fallback; the land garrison reader has a separate, correct return path.
- WU-02. The blob is a square lying flat at the unit's position, its side `Select_Box_Scale` x
  `Scale_Factor` (Nebulon-B 300 x 0.7 = 210 units); a type without a positive `Select_Box_Scale`
  (a squadron's container) has none. FoC masks the ring where the unit is drawn (the stencil in
  `BlobStencilMasked.fx`); project policy: a depth-tested quad, so the hull in front hides it.
- WU-02a (legacy EAWR-7191). On a land map the blob lies on the ground's own vertices, two triangles per
  terrain cell on the ground's diagonal, with a project-chosen 0.4-unit lift, so it keeps the same
  distance to the drawn ground everywhere. The sheet under a ring stays in place until the ring
  reaches other terrain cells; between those the ring's picture moves over the sheet. Heights are
  never moved with the unit: that put the uphill side of the ring under the ground. Every ring on
  land uses this one sheet: selection, the ability area under the pointer (APD-01), healing ranges,
  and the deploy zones with their own lift (LDZ-02).
  The faction's `Land_Mode_Selection_Blob_Material_Name` resolves to the material's authored
  `Texture_Name_2`; missing material or texture emits a load note and uses the space ring. The
  land material's stencil mask is WU-02b. How FoC conforms the blob
  to uneven ground is not captured.
- WU-02b (land; data: `ShadowBlobMaterials.xml`, `BlobStencilMasked.fx`; retail stills, Naboo). A selected company with a team has
  one ring round the team, its side the team type's `Select_Box_Scale` x `Scale_Factor` (stock Stormtrooper team 65); a company
  without a team has a ring per body. The material's first texture is a cut-out disc just inside the ring: rings are not drawn
  inside any selected unit's disc, so the rings of neighbouring squads merge into one outline. The remake marks the discs in
  the stencil and draws each ring outside them. Space rings are not masked (project policy, WU-02).
- WU-02c (land; debug build GSM-01..04; data). A garrison unit (WU-37) uses the faction's
  `Land_Mode_Garrison_Selection_Blob_Material_Name` (`Selection_Garrison_Land`, a thinner green ring) instead of the ordinary
  one. A multiplayer skirmish's starting squads are garrison units (LC-104).
- WU-03. A selected squadron shows the circle of each of its craft (fighter 70 x 0.7 = 49 units).
- Not drawn: the hover highlight blob of own units (`SpaceModeHighlightBlob`; its material is not
  identified, fidelity list).

## Shield and health bars

- WU-10. The bars are drawn in screen pixels over the unit (the command bar's `st_health*` and
  `st_shields*` components).
- WU-11. `GUI_Bracket_Size` 0, 1 or 2 sets small, medium or large bars. Without an override,
  land checks the body's categories in order. Infantry gets small bars, vehicles get medium bars,
  remaining heroes get small bars and other objects get large bars (debug build). In space a fighter
  or bomber gets the small bars, a frigate or capital ship the large ones, anything else the medium ones.
- WU-12. Small, medium and large bars are 34, 68 and 102 reference pixels wide and 2 high (the
  atlas entries), scaled by the UI scale (screen height / 768).
- WU-13. Each frame the bars are scaled by `Land_Health_Bar_Scale` (500) on land or
  `Health_Bar_Scale` (1500) in space, divided by the camera's distance to the unit,
  never below `Min_Health_Bar_Scale` (1) (debug build). The owner's
  retail footage (issue-311) agrees: at FoC's default camera distance (1000) a corvette's medium
  bar is about 100 reference pixels wide (68 x 1.5). A close camera therefore draws large bars:
  a craft's small bar is 51 reference pixels at distance 1000 and six times its width at 250
  (eye check judged at FoC's default distance).
  Deliberate deviation (owner decision) (legacy EAWR-8313): the displayed scale is capped so the authored bar width occupies at
  most 20 percent of the viewport width; height scales with width. The original has no cap; the cap is a presentation
  choice, and the authored scale and minimum still apply below it.
  Retail capture (rig, retail executable, Corellian corvette hovered, closest zoom, 1280 x 720, fog off): the original
  applies no cap: the medium bar is about 445 px wide (35 % of the screen), which matches the formula at a
  camera distance near 214. Ours is capped at 20 percent: at the closest zoom the original's 35 percent would
  cover the ship; at medium and far zoom the width stays below the cap, so ours equals the original there (a
  medium-distance retail still was not obtained: at four notches out the corvette is a few pixels wide).
- WU-14. A bar shows level ceil(10 x fraction) of 0..10; the filled part is fraction x width from
  the left over the black back (`i_bar_control_wide*`) with a black outline of one pixel.
- WU-15. The health bar's colour is its level's texture: black 0, red 1 to 3, orange 4 and 5, yellow
  6 and 7, yellow-green 8 and 9, green 10. The shield bar is always cyan (0, 190, 255).
- WU-16 (hovered squadron health bars). FoC considers only the unit under the pointer and the local player's selection; no
  other unit gets bars, whatever its health. Such a unit shows its bars while it is selected, or,
  when it is not selected, while the pointer is over it or its displayed health is above 0 and below 10 % (both
  strict; 0.1 is a constant in FoC's code, not `Health_Critical_Percent_Threshold`, which FoC reads only for the
  health-critical warning sounds; debug build) (legacy EAWR-9082). A fogged unit shows none. Hovered enemies show
  their bars too. Before the hovered squadron health bars work the remake also showed every craft
  of a squadron while the pointer was over its icon (an un-evidenced remake addition, never
  confirmed in the debug build); the owner reported it drew a bar over every member craft, each
  scaled as if the camera were close to it (WU-13, legitimately large for a small fighter under a
  close camera), so a hovered squadron of several craft showed a wall of oversized bars covering
  them. The squadron's own small bar by its icon (WU-22) already shows its health; hovering the
  icon shows nothing more (owner, hovered squadron health bars).
- WU-16a (land, debug build). Hovering an unselected squad shows one bar over the body under
  the pointer. The bar uses that member's display health, size and model bounds (WU-11 to WU-15,
  WU-18). The same rule covers visible enemies, heroes and their escorts. The glow can cover
  the whole squad and the tooltip can name the squad. The bar follows the current hit on each
  update, with no delay on entry or linger on exit. With `GUI_Hide_Health_Bar` set, hover reveals
  health only while the object is unselected. A selected factory with this flag keeps its health
  hidden even under the pointer. The flag leaves land shields visible whether selected or hovered.
  A selected infantry team keeps one bar showing the mean of its
  members' health fractions, with the garrison flag when applicable. Moving across selected
  members adds no bar.
  Retail capture (Naboo, 1280 × 720, 29 December) showed the green bar move between two
  full-health soldiers in one squad. A wounded member showed a shorter yellow fill. Selecting
  the squad replaced the individual bar with a partly filled yellow-green bar that stayed when
  the pointer moved away. A friendly guard, an enemy field commander and an enemy soldier each
  showed one small bar. Friendly and enemy tanks both showed the cyan and green pair.
- WU-17. A craft of a squadron never shows a shield bar and shows its own health bar only while it
  is shown by the pointer (WU-16); a squadron's container shows no bars in space (its icon does).
  Owner (battle world UI and squadron selection): "hovering a craft shows that craft's stats": the remake shows the hovered craft's
  bar also while its squadron is selected. The debug build reads as if a selected squadron's craft
  showed none (they are selected units). **Deliberate difference** (owner, hovered-craft health-bar policy, 2026-10-01): the
  remake keeps the hovered craft's bar; FoC's behaviour stays recorded here.
- WU-18. The bars sit over the unit: its world bounds' centre moved along the camera's up axis by
  the largest extent of the bounds along it (`GUI_Bounds_Scale` 1, the default) or by the bounds'
  half diagonal (any other `GUI_Bounds_Scale`), times `GUI_Bounds_Scale`. The shield bar is drawn
  there and the health bar below it by the shield bar's height x `Health_Bar_Spacing` (2); without
  a shield bar the health bar takes its place. The projected point is truncated to whole screen
  pixels before the bars are placed there (WSU-54). The health bar shows the unit's display health
  (WSU-52): the hull percent, or for a type that dies with its destroyable hardpoints (HD-21) the
  lesser of that and the combined destroyable-hardpoint percent. Project policy: the bounds are the
  remake's pick box over the hull's own pieces; the shield bubble, cloak and gate meshes are left out, because with
  them the shield bar floated about 120 px above the ship (owner shot, 1334 px wide) where the retail capture
  puts it about 12 px above the silhouette top (1280 x 720). Picking keeps the full box.

## Authored model bounds

- **WUB-01** (debug build, E7654-01). Live model refresh and setup clone creation
  inspect `User_Bound_Min` when a hierarchical render model exists. If that vector
  differs from zero, they install both `User_Bound_Min` and `User_Bound_Max` on the
  model and recalculate its object-space bounds. A maximum alone does not enable
  this branch. The original's render-model bounds and the remake's pick-box policy
  in WU-18 are distinct contracts; this audit supplies no replacement hard
  collision rule. Per-instance bounds and clone lifecycle support remain a gap.

## Hero world identity

- WU-47 (debug build, HWI-1). A named hero (`Is_Named_Hero`) or an explicit
  `Show_Hero_Head` gets the world identity frame and its `Icon_Name`. Generic hero
  identity alone does not enable the head. This is independent of the command-bar
  hero tray. In space a member of a team is represented by the team's identity.
  The squadron path is exclusive: its contained hero does not add a second world
  portrait at a craft's position (debug build, HWI-3, space identity collection).
  This follows runtime team membership, regardless of the container's hero flags
  or portrait. The effective Vader container has an `Icon_Name` but no
  `Is_Named_Hero`; its company's carried hero still shares the squadron icon.
- WU-48 (debug build, HWI-2). Standalone hero identities project the ship's position
  and add 0.048 of the screen height downward, using the same frame and health bar
  as squadron identities. Selection and hover change the frame, not admission.
  An enemy identity hides in fog or stealth; allied identities bypass enemy fog.
  There is no camera-distance admission threshold. The ordinary world UI switch
  hides the identity; the reduced-frame mode retains it. The remake applies these
  rules to visible standalone space heroes and reuses the squadron hit rectangle
  for selection and orders. A visible carrier now publishes its hidden riders;
  the world identity draws the first rider with an admitted authored head,
  using the carrier's position, health, fog admission and selection target
  (WGT-21, WHE-45/47). This minimal representation does not establish retail's
  layout for multiple heads: stacked flagship identities and the hero tray
  remain separate work (legacy EAWR-1194).

The viewer reads `Health_Bar_Scale`, `Land_Health_Bar_Scale`, `Min_Health_Bar_Scale` and `Health_Bar_Spacing`
from effective GameConstants XML (WSU-51/53). Team brackets replace the bounds lift
with `Team_Healthbar_Offset` (WSU-54); squadron containers still have no space bracket.
Missing or malformed constants are diagnosed and their dependent display is omitted.

On land, an original Naboo close-up shows one short green bar over the selected infantry
squad with the pointer away. The viewer groups visible pick bodies by the selected squad
root. The command wrapper has no hull. For a team the viewer takes the mean display health
of visible members, centres the bracket over their posed bounds and applies the team offset.
It reads the team's bracket size and hide flag, using the small bar when no size is authored.
A vehicle with its own command wrapper uses the body's bounds, health and any authored shield
pool. The WU-13 viewport limit applies on land too. The viewer approximates the selected team's
position with the visible members' bounds. No team shield pool is inferred from member health.

Selection reads both authored drag distances for box drawing, release and the
right-button compass/cancel classification (selection S-2/O-2).
- WU-49 (debug build) (legacy EAWR-8668). One collection feeds both identity displays: the space grab-bar update walks
  every object and, for each object that is not a team (squadron) and not a transport, has no flagship data and
  whose type has `Show_Hero_Head`, adds it to the hero list that fills the command-bar hero tray AND gives it a
  floating hero grab bar placed as in WU-48. A team object gets an ordinary grab bar instead; a transport shows
  the heads of the units it carries only when its type asks for contained-hero bars. A structure such as a
  Remake orbital cannon (`Show_Hero_Head Yes`, `DUMMY_ORBITAL_STRUCTURE`) therefore gets a tray slot and a floating
  head at its own projected position, wherever its marker put it. The floating bar's position is the plain
  projected point (no clamp to the screen edge): off-screen it simply is not seen. The remake's tray and world
  identity (WU-47/48) already match this.

## Squadron icon

- WU-49 (retail capture, fighter arrival comparison, 2026-10-04). During hyperspace
  arrival the icon stays at the landing point while the visible craft fly towards it.
  It is visible before the craft finish their jump; it follows neither the leader nor
  the moving formation centre during that interval. Ordinary icon smoothing resumes
  after arrival. The remake places the icon at the published landing point during
  arrival, then seeds ordinary movement from the presented formation centre with zero
  slide speed. The usual downward screen offset still applies (WU-24).
- WU-20. Every squadron the local player sees has an icon: the gripper frame
  (`st_grab_bar`, `i_button_unit_frame_gripper`, Scale 0.6) with the squadron's `Icon_Name` inside
  and a small health bar (`st_health_bar`, Scale 0.8, 16 reference pixels below its centre).
- WU-21. The frame is tinted by the owner's lobby colour in a skirmish
  (debug build: its multiplayer-tactical test; the owner's footage shows blue frames), by the faction's
  `Color` otherwise, as in a campaign battle (WGT-120). While the squadron is selected or the pointer is over the icon the frame is
  the yellow `i_button_unit_frame_gripper_select`, untinted (project: the footage shows it bright
  yellow).
  The named components supply the live viewer geometry: `st_grab_bar` supplies
  `Scale` and normal/hover/selected frame textures, and `Upper_Effect_Offset`
  places the garrison overlay (+Y up). `st_health_bar` supplies `Scale`, `Offset`,
  `Bar_Texture_Name`, `Bar_Overlay_Name`, `Max_Bar_Level` and `Smooth_Bar`.
  Back and overlay sizes come from their atlas regions or loose textures; the overlay chooses
  ceil(fraction x maximum level), clamped to its authored list, and smooth bars
  narrow that overlay from its left edge (CARD-4). `st_garrison_icon` supplies
  the flag texture and its native size for both squadron icons and unit brackets.
  These consumers establish coverage only for these components, not other
  command-bar contexts. Selection-material texture resolution remains a separate gap.
- WU-21a (debug build walk) (legacy EAWR-9033). The icon image inside the frame is multiplied by the same owner
  colour as the frame (WU-21): a plain multiply of the whole image, no team-colour mask or flag, icon
  alpha kept. It stays tinted while the squadron is selected or hovered; only the select frame is
  untinted. It covers every world icon above a unit (ships, squadrons, heroes and structures in space;
  ground world icons get the same multiply, owner decision 2026-11-30, unverified by capture). The
  command-bar hero tray and the land-battle tray icons are not tinted (they keep their slot's colour).
  Project option: Options > Tweaks > Unit icons in battle, "Retail (icon tinted)" by default; "Frame
  colour only" restores the earlier look (icon drawn in its own colours). Presentation only.

- WU-22 (walk [WSU-32](walks/sensors-ui.md)). The icon's bar shows the squadron's health: the mean
  display health percent (WSU-52) of the squadron's current craft. A lost craft leaves the mean; it
  does not count as empty (debug build).
- WU-23. Clicking the icon selects the squadron, as clicking one of its craft does.
- WU-23a (squadron-type double-click selection; walk [WSU-38](walks/sensors-ui.md)). A left double click on an own squadron's icon
  runs the type-on-screen selection for the squadron leader's craft type (the squadron's own type
  when it has no craft left): it adds every own squadron with a craft of that type on screen,
  whether or not its icon is, as a double click on a unit adds its type on screen (selection S-4).
  The release after it does nothing. Debug build: the icon takes the click before the world under
  it; Ctrl selects by class instead (not implemented, as for units); the double-click path reads no
  Shift, so only the first click's Shift toggle applies. A double click on another player's icon
  selects nothing. Project policy (unverified: which craft FoC's team names its leader): the leader
  is the squadron's first live craft in roster order. A craft counts as on screen by its box
  centre, the same rule as a unit's (selection S-3). In M2 every squadron's craft share one type,
  so an X-wing squadron never brings in a Y-wing or TIE squadron; a dogfighting squadron counts by
  its craft, not by where its icon sits in the combat cell's grid (WU-25, WU-26).
- WU-24 (squadron icon placement; walk WSU-34 to WSU-36). FoC's icon follows a smoothed point near
  the squadron (debug build). Each drawn frame the anchor moves with its old speed, then gains
  the leader type's `Max_Thrust`, capped by the fastest live member's current velocity per frame.
  In the idle grid it brakes by the same thrust when its stopping distance reaches the distance
  left. It snaps when the point is closer than one step, or in fast forward. The renderer reads
  presentation-only velocity and idle-grid metadata; canonical snapshots and session hashes
  exclude those fields. The desired anchor remains our published squadron container position:
  the idle-grid point while idle, otherwise the formation centre (WSQ-48).
  After the world point projects to screen space it adds 0.048 of the screen
  height to Y (+Y down), so the icon sits below the squadron's projected centre instead of over it;
  the offset is a plain screen-space addition, so it does not scale or clamp with camera distance
  beyond the ordinary perspective shrink of the whole icon. Before this the remake drew the icon
  exactly at the projected centre, covering the craft (owner, squadron icon placement: "the icons ... covering all the
  fighters"). A joined squadron in the dogfight grid (WU-25 to WU-27) is placed exactly at its
  screen slot without that offset (WSU-36), and holds still as the craft pitch and roll.
  Its size is the data's: the 60-pixel gripper frame at Scale 0.6, 36 reference pixels with the
  frame's transparent border (the owner's retail footage shows the visible frame about 25
  reference pixels across). It looks large next to the ships at FoC's default camera distance and
  small next to them close up.

<a id="ability-overlays-and-control-group-numbers-768"></a>

## Ability overlays and control-group numbers

- WU-43 (walk WSU-33; debug build, AO-01, R983-01, R983-02; data). An allied squadron's icon shows its first unit
  ability's icon only in the active second state; if that slot is not active, it takes the active
  second slot instead. Enemies show no ability overlay. Ready, recharging, disabled and autofire
  without activation show none. The icon uses the same ability art lookup as the unit cards
  ([ability buttons](foc-ability-buttons.md) CBA-04), for example `SPOILER_LOCK`
  `i_sa_s_foil_mode.tga`, at native texture size and scale 1 in the frame's lower-effect slot.
  Its separate quad uses `st_grab_bar`'s `Lower_Effect_Offset`, authored as 0 30: centred
  30 reference pixels above the squadron identity, with +Y up, independent of the frame's
  0.6 scale. The identity remains fully visible. Generic `Overlay_Offset` does not place
  this ability art. The lower effect is submitted in the background layer. The upper effect remains the
  garrison flag (WU-39), so both can show together.
- WU-44 (walk WSU-58; debug build, AO-02 to AO-04, R983-03; data). Every allied unit that gets a bracket
  under WSU-50 can show its active unit ability, including frigates, capitals, stations and a
  hovered individual craft. Space squadron containers get their icon instead. The first active
  slot sets the bracket's icon. An active second slot replaces it if the first is off, or becomes
  the lower effect if both are active. Enemies show neither. This uses the same second-state
  predicate and art lookup as WU-43 (so a unit ability's authored `Alternate_Icon_Name` is
  also the world icon; seen in the retail game on an Awakening of the Rebellion squadron), including timed abilities while active (AO-05: starting
  the reversed expiration timer leaves the recharge counter at zero); a duration dial,
  recharge or autofire by itself adds no world overlay. The `st_ability_icon` component draws
  the texture's native width and height at its component scale (default 1), independent of the
  bar's distance scale. Its centre is above the bracket point by half the scaled bar height,
  half the icon height and 3 reference pixels. It is centred horizontally in space (weather
  can shift it in land mode, out of scope). The debug build submits health, shield, control-group
  text, then ability icon, then the garrison and other effects. Submission order does not
  determine text layering (WU-45). The additional second slot shares the primary icon's component
  point and uses `Lower_Effect_Offset` (not authored on `st_ability_icon`; zero default).
  A second slot substituting for an inactive first slot uses the primary icon slot instead.
  Fog, a point behind the camera or off screen hides the entire bracket.
  A selected land squad's bracket carries the icon centred above the squad's one bar (retail capture,
  same session, Stormtroopers with Spread Out on).
- WU-45 (walk WSU-33, WSU-55; debug build, AO-01, AO-02, AO-07; data). A squadron icon shows its
  control-group digit in `st_grab_bar`'s font and colour: EmpireAtWar-Medium, 9 pt, white,
  outlined, `Text_Offset` -10 -6. A bracket shows its unit's digit, or its parent squadron's,
  using `st_control_group`: the same font, size and outline, `Text_Offset` 0 -32.
  Offsets are relative to the component point, with +Y up; on screen the icon text is 10 reference
  pixels left and 6 down, the bracket text 32 down. Group 0 shows `0`; without membership there is
  no text. The bracket point is truncated to whole screen pixels (WSU-54). Tactical text is queued
  three layers above its component base, capped at layer 6, and remains visible over the ability
  art despite the component's earlier submission; lower-effect ability art remains behind it
  (R983-02, R983-03). The viewer draws the lower effect before the squadron frame and
  identity, and the additional bracket effect before its primary icon; it draws the cached digit after the
  ability texture to preserve this foreground layer.
- WU-46 (project). World overlays read the same `AbilityState` provider as the cards, including
  their live squadron aggregation (space-abilities AB-50). Each visible icon or bracket queries
  at most two authored slots. The provider visits only those slots' holders with sorted snapshot
  lookups; no copied holder vector or scan of unrelated instances. Control-group membership is
  indexed when groups change; ten shaped digits per text style are reused until viewport or font
  changes. Art regions and component effect offsets are resolved at prepare time. Placement uses
  a stack-only rectangle calculation. No new per-frame pass over all units is added.
  The GPU regression control `EAWR_WORLD_ABILITY_ART_CONTROL=off` suppresses only world
  ability art, so pixel comparisons retain identical active snapshot, selection and world
  background, including the pixels visible through translucent identity art.

### Owner and enemy ability state (legacy EAWR-2279)

Retail staging compares an owned and an enemy X-wing squadron (`SPOILER_LOCK`), Victory
destroyer without fighters (`POWER_TO_WEAPONS`), and Nebulon-B (`DEFEND`). This distinguishes
active world art from static ability art in a hover tooltip and from the model's effect.

| Indicator while active | Owner, visible | Enemy, visible | Enemy, hidden by fog |
|---|---|---|---|
| S-foil world icon | Yes, above the squadron identity | None | None |
| Power to Weapons / Defend world icon | Eligible allied bracket under WU-44 | None | None |
| Selected unit card | Owned selection, with active card art | Enemy selection request does not create an enemy card | None |
| Hover tooltip's authored ability art | May show | May show; does not disclose activation | None |
| Folded S-foil model | Visible | Visible | None |
| Defend blue model effect | Visible | Visible | None (inferred: a fog-hidden enemy object is not drawn at all, as `fog/005` shows for the X-wing; no dedicated fogged Defend still) |

Owned units remain known, so an owner fogged row is not a retail state. Presentation admission
still suppresses a hidden ally defensively. Ready, recharge, disabled and autofire without
activation do not show active world art. Model visibility uses ordinary sight and stealth
admission; it does not gain the allied-only gate used for world ability icons.

The 2026-10-09 retail visible series confirms owned active S-foil icons (`guarded_004`,
`guarded_009`) and the inactive control (`guarded_014`); visible enemies have folded wings
without an icon (`guarded_005`, `guarded_006`). The fog series has an active enemy X-wing
without a model, icon or tooltip (`stills_focus`, `guarded_005`), and an owned active icon
(`guarded_004`). Visible owner and enemy Defend shells are also observed (visible
`guarded_023`, fog-enabled but sighted `guarded_002`). The owner capital world-icon row
retains WU-44's earlier debug receipts: enlarged overlapping bars in this fixture do not
provide a fresh positive glyph observation. The tested Victory variant establishes no
distinct additional Power to Weapons model glow. A forced Lua activation of black-market
gated Vengeance `STEALTH` produces an owned purple model and an invisible enemy model;
it does not establish normal button availability or a world-icon rule for that gated case.
Enabling fog alone is not proof that an enemy is hidden: nearby owned units can provide sight.

Source receipt AO-01 is the debug build's squadron-icon update; AO-02 is its bracket anchor and
state update; AO-03 is bracket layout; AO-04 is bracket submission; AO-05 is the ability-state
query, recharge predicate and expiration start. R983-01 resolves the squadron ability setter
to the lower-effect slot; R983-02 traces its separate quad and authored offset through component
rendering. R983-03 resolves the bracket's primary icon setter and additional lower-effect setter
through the component table, paired with bracket layout and rendering. These supersede AO-01's
original generic-overlay interpretation and AO-02's upper-effect interpretation of the additional
bracket ability. Private research receipts stay outside tracked files. `Lower_Effect_Offset`
is applied to both lower-effect paths. The nearby `Build_Dial_Offset` and
autofire overlay fields are not wired into world overlays: this path has no dial or autofire
effect (AO-01, AO-02). `st_ability_icon`'s legacy `Icon_Alternate_Texture_Name` list is not used
by this path: AO-02 sets the texture directly through the ability art lookup. The unit ability's
`Alternate_Icon_Name` override remains pending in the card art lookup's ability coverage (legacy EAWR-760); no M2 overlay in this check authors an override.

- WU-23b (enemy squadron-icon attack input). A right click on a squadron icon acts on the squadron, as a right click on one of its
  craft does: on an enemy squadron's icon a selection attacks that squadron's container (space-fighters
  FO-04), for fighters, bombers and capital ships alike; on a selected or allied squadron's icon
  nothing happens (selection O-1). Debug build: the click's target is the object found under the
  pointer for left and right button alike (walk [WSU-38](walks/sensors-ui.md): an enemy icon's right
  click attacks the squadron). The order point is still the battle plane point under the cursor
  (P-3). The debug build's hardpoint reticle under the pointer replaces the picked object's target
  with its hardpoint's parent, so when specific-hardpoint attack orders land the reticle is tested before the
  icon. Project policy (squadron-icon height and evidence corrections): an icon in a dogfight grid cell (WU-25, WU-26) is targeted where it is
  drawn. Unverified: whether the icon counts as that object pick. Not modelled: the attack cursor over the
  icon (the viewer draws no state cursors yet).

## Dogfight grid

- WU-25. Squadrons dogfighting other squadrons hold cells of FoC's fighter combat grid (debug
  build): 400-unit cells over the map, every odd row shifted by half a cell, a cell's point at its
  centre. A squadron whose target is a craft of a squadron targets that squadron (space-fighters
  FO-04). Every frame, in service order, a squadron whose target is a squadron dogfights while its
  leader is inside the strafe reach plus the target's radius (space-fighters FA-02 to FA-06) or
  while it records the same cell as its target. Otherwise (a target that is not a squadron, no
  target, or the FA-01 approach) it leaves its cell and forgets it. A dogfighting squadron whose
  target records a cell joins that cell: it leaves its old one, is added at the end of the cell's
  list and records the cell. Every joined squadron rejoins each frame, so a cell's list follows the
  frame's service order. When the target records no cell, the squadron records the WU-25a cell
  without joining it. Only joined squadrons are drawn in a cell (WU-26). Two squadrons fighting
  each other thus share one cell from their second frame; a squadron fighting a squadron that
  fights something else records a cell but keeps its icon over itself.
- WU-25a. The search (debug build) starts from the target squadron's own cell: of the nine cells
  around it, scanned row by row from the low corner (rows by increasing y, each row by increasing
  x), a cell some squadron has joined scores 0 and any other the squared distance from its point to
  the target; the first strictly lowest score wins. It runs before the searching squadron leaves
  its own cell, so that cell counts as joined. FoC's search can widen ring by ring (at most 64
  cells), but on the combat grid every scanned cell is a candidate, so the first ring always
  decides; FoC clamps the nine cells to the map's grid. A reach of 400 / sqrt(2) around the cell
  point only steers the leader toward the point; it does not decide the cell.
- WU-26. Every held cell lays out the icons of its squadrons as a box (debug build): ceil(sqrt(n))
  columns 30 reference pixels apart, the first row starting half its width left of the cell
  point's screen position, the rows 30 reference pixels apart, in the cell's list order (WU-25).
  The cell point's height is the `Layer_Z_Adjust` of the craft type of the cell's first squadron
  (debug build): a constant, so the grid stands still while the fighters pitch and climb (stable dogfight icon grid);
  the remake does not follow a squadron's own height or the fight's average. The type is that
  squadron's first live craft's (squadron-icon height and evidence corrections), so the grid doesn't drop to 0 when its first craft dies.
  Unverified: which of the squadron's objects FoC takes the type from. The rows' direction
  (downward) is unverified.
  **Deliberate deviation, owner 2026-10-06** (legacy EAWR-1733): the remake retains
  each icon's slot in a four-column grid and retains the initial anchor height
  until the cell has no joined squadrons, instead of FoC's count-dependent
  re-pack. Vacancies fill without moving occupied slots; a return recovers its
  old slot while it remains vacant. This avoids leave/rejoin jumps even when
  occupancy crosses a square-root boundary. [WSU-36](walks/sensors-ui.md#squadron-icons-render-frame)
  defines the slot lifetime and small-fight layout; the retail rule above is
  unchanged as evidence.
- WU-27. Project policy (unverified): the remake draws an icon's centre where FoC sets the icon's
  drag position; FoC's grid starts at the space map's box (walk dogfight WDF-05) and the remake lays it
  from the same corner: the box is the map's declared extents about the origin (the box the fog grid and
  the playable bounds span), carried into the session and read by the viewer, with the truncated row and
  column and the clamp at the low x. The grid has no upper edges. Since the squadron dogfight pairing and chase work the sim flies the dogfights over
  these cells (space-fighters FD-01 to FD-03) and the snapshot carries each squadron's cell, so
  the viewer draws the icons from the sim's cells; the service order is ascending squadron ID (FoC services each craft
  and the order across squadrons was not traced); and the icon jumps to its slot where FoC slides
  it.

## Launched-craft flag

- WU-37 (hangar-launched craft flags). A hangar-launched squadron's icon, and the unit bracket of every marked ally unit (WU-39a),
  carries a small white flag. The hangar spawner
  marks every craft it creates, and the team object that holds them, as a "garrison unit".
  The campaign-to-space-battle starting-force path marks escort objects, rather than every starting
  unit: for each starting object it creates one new escort object per entry of the object type's
  `Space_Escort_Unit_Types`, flagged as an escort, and the battlefield object placed for any
  escort-flagged parent (also each member ship of an escort-flagged fleet) is set as a garrison unit.
  Space skirmish starts use a separate path that creates no escorts, so their starting units stay unmarked. Land starting
  forces are the player's free garrison (LC-104) and their members are marked, as are the members of a company landed
  from a pending garrison entry (LC-105): the retail still on Naboo shows the flag on all four starting squads. The remake
  publishes the mark from the registration.
  The remake marks the escort objects of a space entry the same way, from the type data (no fixed
  type list), and records the initial marks in the replay header (extension 22) so a replay restores
  them. Evidence: debug build, starting-force creation for both sides of a space conflict and the
  battlefield placement loops (legacy EAWR-9433). Space reinforcements create their teams with the marking gate off in both the skirmish
  and persistent-fleet branches; purchased hyperspace arrivals therefore stay unmarked, as in
  the remake's reinforcement path. Evidence: debug build, reinforcement team-creation gates.
  Craft a script spawns are not known to be marked: the remake leaves
  them unmarked until that is traced. Evidence: debug build (the spawner's per-craft and per-team
  marking; the start's marking gated on the escort property); a retail still on the rig, a launched
  X-wing squadron's two icons showing the flag beside a launched enemy squadron's icon without one.
  The mark belongs to each object and is latched when the hangar creates it; it is not a query
  of the surviving hangar roster. Changing ownership retains it. Adding a craft to a team
  does not copy either object's mark to the other. `REPLENISH_WINGMEN` retains an existing
  parent's mark, but creates unmarked wingmen; without a parent it creates an unmarked team,
  even when the retained leader is marked. Evidence: debug build, marking writes and their
  callers, ownership-change path, team creation/join paths and both replenish branches (WU-37).
  Losing the last original craft does not clear a surviving team's mark: loss removes the
  registered craft, while the object mark remains independent of that registry. When the
  team itself dies its mark leaves with it (debug build: object marking getter/setter callers,
  space hangar birth and destruction paths). The remake retains the object and team marks
  in canonical state block GRSN v1; copied snapshot flags stay outside snapshot canonical bytes.
  The mark gives an available AI free-store candidate an additional weight of 2 (PL-20),
  including at zero path cost; the remake does not yet apply this AI preference.
  Population registration instead uses the spawned type's
  population value and member shares without testing the mark; it is not a cap exemption.
  Evidence: debug build, AI candidate weighting and both population-registration paths.
  Station-upgrade replacements retain a pre-existing mark; stock M2 station starts are
  unmarked, while a synthetic generic free-garrison station birth exercises this retention.
- WU-38. The icon update draws the flag on a marked squadron's icon only in space mode and only
  when the object is an ally of the local player, so an enemy squadron's icon never shows it
  (debug build; the retail still shows an enemy launched squadron's icon without the flag).
  The flag is one of the frame's overlay images, set by the icon update on every refresh, so it
  follows the marking and leaves with it; it shows whether the squadron is selected or not.
- WU-39. The flag's art is the `st_garrison_icon` component's `Icon_Texture_Name`
  (`i_garrison_flag.tga`, 12 x 14 pixels in the command-bar atlas: a white pole with a white
  pennant), drawn at scale 1.0 in the reference layout (the ui scale of WU-20). The frame's overlay
  offset is the `Upper_Effect_Offset` of `st_grab_bar`, "15 -15" (data). The retail still measured at
  1280 x 720: flag centre 14 px right and 15 px below the frame's centre, seen size 7 x 11 px
  (reference: 15 right, 16 below; 7.5 x 11.7). The remake draws the texture's centre 15 reference
  pixels right and 15 below the frame's centre (Y down on screen).
- WU-39a (unit-bracket flag; debug build, bracket build, update and layout) (legacy EAWR-6931). The unit bracket
  (the health-bar group of a selected unit, the hovered unit, a unit under 10 % health, or one whose grab bar
  is in its selected state) has its own copy of the same `st_garrison_icon` component. On every update, for
  an ally of the local player in space and land mode, the icon is set when the unit carries the garrison mark
  (WU-37) and cleared otherwise; an enemy's is always cleared. It is therefore drawn for a single marked ship
  (a hangar-listed corvette or frigate, also while it arrives by hyperspace and after) and for a hovered marked
  craft; a purchased reinforcement and a starting-force ship that is not an escort object are unmarked and show none. A team object in
  space has no bracket (its icon is the grab bar, WU-38). The flag is the texture's native 12 x 14 pixels times
  the unit type's `GUI_Bounds_Scale` (default 1), at the bracket point's row, its centre shifted right by half
  the scaled health-bar width plus half the flag's width: flush to the bar's right end. Fog, a point behind
  the camera or off screen hides it with the rest of the bracket. The remake draws it with the same
  candidate list as the bars; it does not yet draw it for a bracket whose bars are all hidden (debug-build
  layout code shows the icon whenever the bracket exists; deviation, unverified in a capture). A marked unit's
  space selection ring stays the ordinary one: the original never draws the faction's space garrison ring
  material (WU-01g).
- WU-40. The flag is unrelated to the command bar's garrison respawn counter, which reuses the same
  component name in land mode (debug build: a separate grab bar shown at the top left of the screen).

## Hardpoint reticles

- WU-30. While the pointer is over a selectable unit with hardpoints (own or enemy, not fogged),
  each of its targetable hardpoints that still stands shows a reticle; a destroyed one loses it. An
  enemy's disabled hardpoint shows none (nothing is disabled in M2).
- WU-54 (retail enemy-icon hover overlap, 2026-10-10). An enemy squadron world icon over an
  enemy capital's visible hull takes the hover: its frame highlights, while the capital's
  tooltip and hardpoint reticles do not appear. Moving onto visible hull clear of the icon
  shows the capital tooltip and reticles (WU-30). Observed with a TIE icon over a Star Destroyer,
  entering the icon from empty space, with fog off. An owned-icon overlap remains unverified;
  this capture does not qualify WU-41's retention by an already-visible reticle.
- WU-31. The reticle is `HardPoint_Target_Reticle_*_Screen_Size` (0.03) of the screen wide and 4/3
  of that share of the screen high, centred on the hardpoint. Both shares are of the whole
  screen (the HUD's 0..1 screen units), so the size is fixed on the screen: it is not scaled with
  the camera distance, not clamped and not relative to the ship's size, and a far corvette
  shrinks under reticles that stay the same (hardpoint reticle scaling, debug build). On a 16:9 screen the reticle is
  wider than tall (57.6 x 43.2 pixels at 1920 x 1080, 38.4 x 28.8 at 1280 x 720). The whole
  64 x 64 reticle texture is stretched over the rectangle (texture coordinates 0..1); the art
  mostly leaves a transparent margin, so the visible ring is a little smaller. Every frame the
  rectangle is sized from the enemy share; the friendly share (also 0.03) only sizes a
  friendly ship's reticles when they appear (debug build). EAWR deviation (legacy EAWR-5599): retail takes
  the width from the screen width, so the reticle stretches on wide windows (1.75 wide:high at
  21:9, 2.67 at 32:9); EAWR sizes both axes from the screen height (width = share x H x 16/9,
  height = share x 4/3 x H), identical to retail at 16:9 and aspect-stable elsewhere. Initialization aligns both corners
  of the rectangle for either team to the pixel grid with a half-pixel offset (debug build);
  it does not floor the width and height separately. That initialization does not establish
  that the first visible retail frame is snapped. Retail hover stills and a sampled appearance
  transition video at 1280 x 720 are inconclusive on visible snapping: the filtered art's
  transparent margins do not expose the rectangle bounds, and sampled frames do not establish
  the first rendered frame. A flash-only reticle without hover was not observed. Project
  policy: the remake retains fractional rectangles until a retail observation distinguishes
  them from snapped ones; this does not assert that retail never snaps.
- WU-32. The art is the hardpoint type's `HardPoint_Target_Reticle_*_Texture` (weapons, engines,
  shield generator, docking bay, generic); the hardpoint under the pointer shows its `_Tracked` art.
- WU-33. The tint is the hardpoint's health: green (32, 255, 32) from 66 %, yellow (255, 255, 32)
  from 33 %, red (255, 32, 32) below, grey (128, 128, 128) while disabled.
- WU-34. The reticle is centred on the hardpoint's attachment bone as the ship is drawn that
  frame: the bone's world position on the animated model, bank and pitch included, projected
  by the tactical camera (debug build). Nothing hides it: the point is not tested against the
  hull or the screen edge. So FoC's reticle stays on its bone at any camera pitch and through a
  bank.
- WU-35. Project policy (hardpoint reticle scaling): the remake takes the attachment point at the model's bind pose
  (the combat table's hardpoint position, in the unit frame) and places it with the unit's drawn
  pose, Rz(yaw) Ry(pitch) Rx(roll) (R-ROT-01), the same transform the model is drawn with. An
  animated attachment bone is not followed; fidelity list. Before the hardpoint reticle scaling work (legacy EAWR-515) the anchor took the yaw
  alone, so a banking ship's reticles drifted off the hull, most visibly under the steep camera
  pitch of the then -60 degree `Pitch_Min` owner override, since removed (legacy EAWR-9089) (the reticle pitch gap).
- WU-36. After a click that targets a hardpoint, its reticle flashes: it halves in width and
  height and back every 3 frames for the flash's loop count (debug build). Hardpoint targeting
  belongs to the specific-hardpoint attack-order implementation (WU-41, WU-42).
- WU-41 (specific-hardpoint attack orders, debug build). The hardpoints are picked by the reticles' own rectangles: the last drawn
  reticle whose rectangle holds the pointer is the one on top, and it replaces the object the pick ray
  found. The test runs before the squadron icon's (the icon rule WU-23 comes after it, enemy squadron-icon attack input). A
  reticle under the pointer keeps its unit hovered, so moving onto a reticle beyond the hull's pick
  volume keeps the reticles. A right click on it orders the selection to attack that hardpoint of its
  unit ([space orders](space-orders.md) OR-20); a left click selects its unit (project choice, unverified).
  In land skirmish a hostile reticle targets the marked body and slot. As a project control, a plain
  right click on an owned carrier or structure's reticle uses the same boarding or unload rules as
  its hull ([land combat](walks/land-combat.md) LC-97 and LC-98). The marker identifies the body
  even over empty ground or another unit. If no selected entrant qualifies or there is nobody to
  unload, the host refuses the order and the click does not also move the selection.
- WU-42 (specific-hardpoint attack orders, debug build). After an attack order on a hardpoint its reticle flashes for 60 render
  services: it shows the `_Tracked` art, half its width and height for the first three services and
  then toggling between half and full size every three, whether or not the pointer is over the unit.
  The flash ends early when the hardpoint is destroyed. The cursor keeps its plain attack look (no
  hardpoint cursor).
- WU-60 (debug build + rig capture; attack-order target flash). After the local player orders an attack on an object
  (and after a targeted ability on an enemy object), the client lights the target model up: the whole model's light
  scale RGB is multiplied by 1 + `GUI_Flash_Level` x remaining/`GUI_Rapid_Flash_Duration`, so a pulse starts at
  1 + level (4.0 in stock data) and falls linearly to 1. The pulse restarts twice: three pulses, then nothing (the
  count of 3 is fixed by the game; the slow `GUI_Flash_Duration` single flash is the selection flash and is not used
  here). Alpha is untouched. A squadron target flashes every member. It is local presentation only: it runs in the
  order's UI path, never through the event queue, so the other players and replays see nothing, and it stacks with
  the hardpoint reticle flash (WU-42). It applies only while the object's model is drawn in tactical mode and the
  object is selectable. Timing, observed on a 30 fps rig recording of a right click on an enemy cruiser: the game's
  clock moves in whole logical frames and a pulse expires when its computed remaining time is nonpositive. Floating
  point subtraction and render-service rounding can extend a pulse: in the recording the
  stock 0.1 s pulse spans four frames (multipliers 4, 3, 2, 1 of RGB), the three pulses 12 frames (0.4 s); the
  original timing is retained here as evidence; the remake uses the gentler envelope WU-61. One recording:
  the exact original frame counts are unverified at other frame rates. A read-only debug-build recheck confirms
  that the clock is elapsed logical frames divided by logical frames per second, so it follows game speed and pause
  (TM-01/02/07), rather than wall time. WU-61 deliberately retains the owner's real-time clock policy.
- WU-61 (owner presentation decision; gentle attack feedback). Only a hull-target attack flashes the ship.
  A hardpoint-target attack keeps its reticle feedback (WU-42, debug-build evidence), with no ship flash.
  This corrects WU-60's earlier stacking choice; the cruiser recording did not establish hardpoint stacking.
  The ship feedback uses WU-60's three linear-fade pulses: peak at the start, fading toward normal brightness.
  Each pulse lasts the authored `GUI_Rapid_Flash_Duration` in wall seconds (stock 0.1 seconds, nominal 10 Hz).
  This restores the original's authored rate and easing after the owner's follow-up request. The original
  samples a logical-frame clock and restarts on a render callback at expiry, so observed frame rounding can
  extend its pulses (WU-60); our unscaled continuous clock keeps the authored cadence independent of frame rate.
  The stock peak is twice the current hull light RGB, controlled by `order_flash_peak_multiplier`.
  The original peaks at about four times that light; we use 2.0 because of the owner's photosensitivity concern.
  The former 1.2 peak was too subtle after the shorter rapid pulses were restored. Weaker authored
  `GUI_Flash_Level` values reduce the added light proportionally; stronger values cannot exceed this peak.
  Above a 1000 by 1000 source-unit world bounding footprint, amplitude decreases inversely with its area;
  area-weighted added light is bounded even on very large hulls. Alpha and colour ratios are unchanged.
  The brightness cap and footprint scaling are presentation comfort limits requested by the owner.
  Retrigger admission is a deliberate safety deviation: an attack on a target already flashing, or whose
  burst ended less than one real second ago, still issues its order but does not restart or extend the flash.
  The quiet interval runs from the end of the complete three-pulse burst, without being extended by refused
  repeats. Squadron container/member aliases share one gate; another target has its own independent gate.
  Unscaled presentation frame time drives it, including during pause and fast-forward, with no simulation tick work
  and no flash work after the active and admission maps empty.
- WU-51 (debug build; retail station-upgrade hover). A targetable reticle under the pointer
  immediately shows its hardpoint's `Tooltip_Text`, resolved through the game's text database,
  followed by ` - N%`. N is the nearest integer to 100 times current health divided by maximum
  health, clamped to 0..100 (zero when maximum health is nonpositive). Maximum health is the object's own, with its
  AI owner's difficulty (WTA-46) and health bonuses (WPR-51) applied; the health bar uses the same maxima, so an
  untouched station of an Easy AI shows 100%. The world-reticle path
  does not read `Tooltip_Delay`; that tag belongs to other tooltip paths. A flash alone does
  not open a tooltip. Destroyed hardpoints have no reticle or tooltip. A disabled hardpoint
  retained by a station level-up is still standing and shows the friendly grey repair reticle
  and its tooltip, including 0%; enemies' disabled hardpoints have no reticle. Fog and invisible
  enemy stealth suppress the owning unit and tooltip through the ordinary world UI admission.
- WU-52 (debug build). The title uses `Tool_Tip_Font_Name` and `Tool_Tip_Font_Size`;
  the health-bar row uses the height of `Tool_Tip_Small_Font_Name` and `Tool_Tip_Small_Font_Size`.
  Effective data selects Arial at 7 and 5 points. The title and border are (51,113,190),
  with border alpha 200; the background is (15,25,45), alpha 240. Below the title is a
  health bar 0.1 of screen width, 0.4 of the small font row high, centred vertically in
  that row: green (24,168,42) for the filled part and dark red (112,0,0) for the remainder.
- WU-53 (debug build). The tooltip starts at pointer X and pointer Y + 32 pixels. Placement
  clamps using the unpadded content width and height at 0.98 of screen width and height.
  The frame then adds 0.0035 of screen width/height padding on each side, so its outer right
  and bottom edges can extend two padding margins beyond that limit. The border is 0.0014
  of screen height thick.
  The remake shapes one cached title when its name, integer percentage or font size changes,
  selecting the tooltip within the existing reticle pass, with no additional unit scan.
  Missing text uses the established UI-T3 key fallback and records a diagnostic; missing font
  data keeps the project's 7/5-point fallback. The current battle UI uses the English text
  database, like its default tactical HUD language.

- WU-62 (owner presentation requirement; squadron visibility continuity). A squadron icon that
  returns after fog, screen culling or the cinematic camera starts at its current desired anchor,
  rather than sliding across the screen from its last drawn position. Ordinary consecutive
  visible frames retain WSU-34's slide. Arrival still owns its landing anchor (WU-49), and a
  joined combat icon resumes at its current grid slot (WSU-36). The viewer detects the gap in
  the existing icon pass; it adds no simulation work or extra scan of hidden units. Fighters,
  bombers and other squadron identities share this path. Standalone hero identities and unit
  bracket overlays already project their current world positions without a retained slide.
  A read-only debug-build recheck (IV-01 to IV-04), consistent with WSU-34 and WFO-34,
  confirms that squadron HUD render service stays registered across visibility changes and
  advances its anchor before projection and screen culling. The original keeps tracking while
  hidden; the first-visible snap is the owner's permitted implementation alternative here.

## Cases

- C-1. A selected Nebulon-B shows a 210-unit green ring, a cyan shield bar and a green health bar
  over it (WU-01, WU-02, WU-15, WU-18).
- C-2. A ship at half hull shows an orange health bar filled half way; with its shield gone the
  shield bar is empty (WU-14, WU-15).
- C-3. A selected Y-wing squadron shows a 49-unit ring per craft and a yellow icon frame; hovering
  one craft shows that craft's health bar and no shield bar (WU-03, WU-17, WU-21).
- C-4. Hovering an Acclamator shows a reticle per targetable standing hardpoint, green while
  healthy (WU-30 to WU-33).
- C-5. An unselected, unhovered ship at 5 % hull shows no bars; hovered, it shows a red health bar
  (WU-16).
- C-6. Two squadrons attacking each other's craft share one combat cell: their icons sit side by
  side 30 reference pixels apart at the cell point; a squadron attacking a ship, or a squadron
  that fights something else, keeps its icon over itself (WU-25, WU-26).
- C-7 (hovered squadron health bars). Hovering a squadron's icon (not one of its craft) shows no bar over any of its
  craft, only the icon's own small health bar (WU-16, WU-22).

## Unverified

- The skirmish's ring colour (WU-01) and icon frame colour (WU-21) are read from the footage: which
  of FoC's two multiplayer tests the skirmish passes was not traced.
- `GUI_Bounds_Scale` default 1 (WU-18) is inferred from the M2 ships, which do not set it.
- The dogfight grid's origin, anchor, service order and jump (WU-27); its rows' direction (WU-26).
- Whether a script-spawned craft is marked as a garrison unit (WU-37); the overlay offset's Y direction is taken from the retail still (WU-39).
- The bracket flag's exact pixel offset and size (WU-39a): derived from the debug build's layout code, not yet seen in a retail capture; whether it shows while every bar of the bracket is hidden.


Off-screen ping arrows: the project insets the free-view border by 40 reference pixels,
merges arrows less than 56 reference pixels apart and retains at most six groups on each edge.
These dimensions are presentation choices; they scale with the UI.
Arrows are 52 by 40 reference pixels at a 720 pixel viewport height, pulse from 60% to full
opacity on TM-08, and fade over 0.2 seconds when entering or leaving the view. The white outline
is 2 reference pixels; these are project presentation choices.
The tail reaches 70% of the half-length behind the centre and the notch 35%; the caption is
14 reference pixels and the clickable half-extent 30. A target behind the camera projects four
viewport widths in its view direction. These are project presentation choices.

# Spectator ping marker

The spectator-only world ring uses `ping_spectator_ring_segments` (24 segments), with the same reference width as the edge arrow.
Its wall-clock lifetime uses the viewed player's authored beacon lifetime (or the first available battle beacon rule when the spectator has no player).
