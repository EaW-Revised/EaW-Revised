<a id="foc-tactical-space-minimap-455"></a>

# FoC tactical space minimap (minimap contents and camera input)

## Applicability

The minimap in the Forces of Corruption space tactical command bar on the pinned FoC build: what it
draws, how it maps the battle, how often it updates and what the pointer does on it. The rules were
read in the FoC debug build (the radar map, its renderer, the game mode's per-frame radar update and
radar icon submission, the command bar's mouse handling and component action table) unless marked
as project policy. Evidence IDs MME-1 to MME-12 map to research notes kept outside the repository.
Values are from the FoC `RadarMap.xml`, `GameConstants.xml` and object XML.

The remake implements it in `presentation/ui/minimap.hpp` (settings, mapping, blips, guide, fog), the
Godot `EawrMinimap` control (drawing, pointer) and the viewer's live battle glue. It is presentation
only: it reads the newest snapshot, the selection and the camera; a left press or drag moves the
camera, a right click becomes the same move order as a right click on empty space.

## Live land radar

Land uses the same shell radar rectangle, world-to-radar transform, owner and
capture colours, and clipped white guide as space. The frame and the terrain
layer follow MM-20, MM-22 and MM-23, map objects under fog MM-21. Source +Y
points up. The terrain layer is rebuilt at the new radar pixel size on resize.
The guide follows the current viewport rays against the same terrain as
picking, with the pivot-height plane for corners beyond the map.

The land backdrop, fog colour and guide shape read `Land_Backdrop_Texture_Name`,
`Land_FOW_Color` and `Land_Is_Guide_Rectangle`. Missing settings leave the terrain
without a grid, with half-dark shading and a four-corner guide. Scaled icons
use `Radar_Icon_Scale_Land` when available, retaining the authored fixed size
when land dimensions or scale are unavailable.

The [land visibility grid](walks/land-combat.md) (LC-85/87) has its own origin
and cell spacing. Its extent includes one more spacing than the camera.
Each changed local grid is shown together, with the published visibility bytes
modulating the fog colour. The reveal bypass clears this layer. Ordinary contacts
read the snapshot's visibility, independent of the space radar grant (MM-24).
A missing or mismatched normal grid clears the contacts.

Each unteamed vehicle keeps its physical ID and type. Formed teams use one
command root, the resolved team type, the first surviving member's facing and
sight, and the mean of visible members only. This conservative land policy
keeps hidden motion out of the marker. Live structures, capture points and
retained models use [WNO-41/43/44](walks/neutral-objects.md). A retained
marker reads the stored identity, position and owner until its model retires.
The team policy and terrain guide are project choices. MM-20 to MM-23 were read
in the FoC debug build for land; the space evidence below does not establish
other land behaviour.

- MM-20 (debug build; `RadarMap.xml`). Each `Passability_Color_Settings` entry
  under `RadarMapSettings` names an environment (Temperate, Arctic, Desert,
  Forest, Swamp, Volcanic, Urban, or Default) and colours per cell class
  (`passability_clear`, `_steep`, `_water`, `_obstacle`, `_wall`,
  `_impassable`, `_infantryonly`). The map header's mini chunk 6 selects the
  environment. The Default fallback for an unnamed environment or colour
  follows the authored comment in the file.
- MM-21 (debug build; object XML). A map object without the
  `HIDE_WHEN_FOGGED` behaviour counts as never fogged: it stays on the radar
  under fog, and its capture colour is its owner's, not the fogged grey (stock
  `Reinforcement_Point`). A capture point with the behaviour and
  `Initial_State_Visible_Under_FOW` (stock mineral, outpost and shield pads)
  shows from the start as a grey memory. An initially known non-capturable
  reinforcement point keeps its owner colour in memory (Naboo start capture).
- MM-24 (Naboo start capture, debug build, object XML). The enemy landing
  point and the two shields show through fog. Land uses local sight or reveal
  for ordinary enemies, with the type, stealth and jamming exclusions retained
  (project policy for standalone battles). A raised base shield or highlighted
  reinforcement point submits its range icon in the marker colour at alpha
  100, with world half-size equal to the shield or enabling radius. The viewer
  uses the deployment preview for highlight and a live shield without
  `Base_Shield_Always_Off` as a proxy for raised status. Dynamic base shield
  power state is unavailable in the land snapshot.

  In a 20 December debug-build skirmish on Naboo, the original game reported
  two Rebel-owned central reinforcement points and one neutral point. The radar
  showed two red points and a grey one both before and after the local Empire
  player revealed the map. The earlier all-red frame lacks an ownership read.
  Compare colours at the same ownership state. A two-human start with three
  unclaimed points should show three grey markers until capture (MM-21).
- MM-22 (debug build; map data). The radar frames the map's playable box (map
  mini chunk 0x103, fields 5 and 6), widened to a square (MM-02). A map without
  a non-zero pair frames its height samples (project fallback).
- MM-23 (debug build). One sample per radar pixel, taken at its top-left
  corner. Outside the playable box the pixel is black. A cell is water if its
  passability has the water bit, or the map's water render mode is not 0 and
  the ground is at or below the water elevation. Otherwise the first of steep,
  obstacle, infantry only, impassable, wall (either faction) and clear decides.
  Primary occupation classes combine with the map by name (WLPA-03/63). The original builds the layer
  at load, not during the battle. The radar fog colour (`Land_FOW_Color`) and
  grid lie over it. Not modelled: river tracks raising the water elevation,
  and a secondary occupant's own class.

## Interface

Input: copied live radar candidates (type, owner, position, facing and admission state), separate
previously revealed retained-model identities, the selection, the local
player's fog cells (or, in a battle without fog rules, the local team's sensor revealers), the
camera's frame and target bounds, and the shell's `radar` mesh.
Output: the minimap image inside the radar mesh; camera moves and move orders from the pointer.

## Rules

- MM-01 (MME-1). The space minimap reads `RadarMapSettings` in `RadarMap.xml`: the backdrop
  `Space_Backdrop_Texture_Name` (`i_radar_map_grid.tga`), the fog colour `Space_FOW_Color`
  (25, 66, 120, 100) and `Space_Is_Guide_Rectangle` (No: the camera outline is a trapezoid).
- MM-02 (MME-9). The minimap spans a world square: the camera's target bounds, widened on their
  shorter axis to the larger half extent around the same centre. The bounds themselves are the
  playable rectangle. The remake's bounds are the project's space camera config (project policy
  until the retail bounds are read from map data).
- MM-03 (MME-11). The minimap frame runs from -1 to 1 across the square, +x right and +y up (world
  +Y up on screen). The engine can flip the map but resets it at the start and never flips it.
- MM-04 (MME-1, MME-8). The minimap is rebuilt every rendered frame: every blip and the camera
  outline. The fog layer is rewritten nine texel rows a frame into a second buffer, which replaces
  the shown one when all rows are done; a new fog source rewrites every row at once.
- MM-05 (MME-3). A selected unit takes `Radar_Selected_Units_Color` (209, 255, 209, 255) while
  `Radar_Colorize_Selected_Units` is Yes. `Radar_Colorize_Multiplayer_Enemy` (No) does not apply.
- MM-06 (MME-4, MME-5). Per type: `Is_Visible_On_Radar` (default No), `Is_Visible_On_Enemy_Radar`
  (default Yes), `Radar_Icon_Name` (default `i_radar_default_blip.tga`), `Radar_Icon_Size` (default
  0.05 0.05, the quad's half extents in minimap units), `Radar_Show_Facing` (default Yes) and
  `Radar_Rotate_Icon` (default No). Icons come from the command bar's mega texture.
- MM-07 (MME-3). In skirmish a blip's colour is its owner's player colour (the lobby colour). An
  owner without a lobby slot (a map's Neutral or Pirates objects) takes its faction's `Color` from
  the VFS-winning files in `FactionFiles.xml`: grey for Neutral, orange for Pirates, as the retail
  Coruscant still shows. The expansion registry also supplies Hutts orange (WNO-40). Later
  same-name faction definitions replace earlier colour inputs, including no-colourisation fallbacks.
- MM-08 (MME-4, MME-6). A blip is its icon on a quad centred on the unit, half extents from
  `Radar_Icon_Size`, turned by the unit's facing less a quarter turn when the type shows facing; a
  facing of exactly zero is not turned. The icon list is submitted from its end, so the first unit
  is drawn last.
- MM-09 (MME-7, MME-12). The camera outline: the rays through the viewport's four corners meet the plane at
  the reference height (the mean height of the playable factions' radar-visible objects at the
  start). Our implementation currently excludes Is_Special_Weapon_In_Space objects despite
  their radar visibility; this departure is unverified and a retail read is pending. If either upper ray meets that plane behind the near face or beyond the far face, both
  upper points use the plane's cuts through the far face's vertical edges. If either lower ray
  meets it behind the near face, both lower points use the near face's vertical-edge cuts and
  both upper points use the far face's cuts (debug build: radar update and expanded frustum
  intersections). Depth is along the view direction, not radial distance from the camera.
  The four points are joined by white
  lines, cut where they leave the minimap. A rectangle guide (MM-01) joins their bounding box
  instead.
- MM-10 (MME-8). The fog layer has one texel per minimap pixel (the radar's screen size, rounded
  up). A texel in the playable rectangle whose world point is fogged for the local player takes the
  fog colour; the rest is clear.
- MM-11 (MME-10). Contemporary controls: a left press on the minimap points the camera at the world
  point under the pointer; while the left button stays down over the minimap, a move of more than 12
  pixels from the press starts a drag, and from then every move re-points the camera. A right release
  on the minimap orders the selection to move there (with the attack-move and guard modifiers of a
  right click). A left double click also points the camera and ends a tethered camera.
  In a local land skirmish the viewer uses the same source point for camera focus and movement.
  It rejects padding and points outside the sampled ground or a supplied playable rectangle.
  Only a valid double press ends tracking (TT-10). A right release sends a plain move at the
  terrain height to controlled, owned squads, even under fog. No blip supplies a target.
  Placement and pending targeting take precedence. Land currently holds attack-move, guard,
  waypoint and modifier requests without sending a command.
- MM-12 (MME-2, supplemented by WNO-41/44). A live unit requires radar type permission and
  local visibility or active interdiction; enemy radar permission, jamming, stealth and nebula
  exclusions still apply. The radar permission requirement applies to a player that has a radar permission list or, in a skirmish, is taken to have an empty one (WRAD-06); a campaign battle, single-player or multiplayer, has no such list (owner ruling: the radar-source rule exists only in skirmish) (legacy EAWR-7856), so enemies stay on the minimap under the ordinary gates with no station needed. `Visible_On_Radar_When_Fogged` also needs no local sight, so such a type
  shows under fog; it and replay bypass the hidden-model
  and radar-fade rejection. A model a script hid (`Hide_Object`) counts as hidden, so it shows no live blip
  (debug build radar icon admission; a mod's invisible helper ship, such as a skirmish AI's yard builder,
  stays off the radar). Previously revealed retained fog models use a separate remembered
  radar pass, never a live target. Asteroid fields, ion storms and nebulae never show as ordinary
  blips. Capture colours follow WNO-43, including raw-fog Neutral colour and capture progress,
  after selected recolouring. See the [neutral-object radar rules](walks/neutral-objects.md).
  Initial knowledge also admits the remembered path (MM-18).
- MM-13 (MME-6). Draw order: the background layer (MM-14), the fog layer, the backdrop grid, the
  point layer, the unit icons, the camera outline, all alpha-blended. The backdrop quad's texture coordinates run 0 to 25 with
  wrapping, so the 32-texel grid tile repeats 25 times on each axis (the retail still shows a line
  about every 6.5 pixels on a 164-pixel minimap).
- MM-14 (MME-6). The background layer: in space the renderer fills it with the `<Color name="space">`
  entry under `RadarMapSettings` (12, 30, 51, 255), opaque, over the whole square. It is the navy seen
  in revealed areas of the retail stills; fogged areas add the fog colour on top (16, 47, 87 in the
  fog-on still).

- MM-15 (MME-13; owner playtest, 2026-10-02). A fighter squadron presents one radar identity.
  The debug build's team path uses the arithmetic mean of current member positions, its first
  member's facing, and the team leader's radar fog admission. This centre is independent of the
  world icon's idle or combat grid anchor. The debug build creates a separate team from
  `Create_Team_Type`, defaulting to `Team`; that type supplies the icon style and geometry.
  A live member craft's `Is_Visible_On_Radar` permission admits the squadron even when
  its team type omits that flag. A paired stock debug-build capture shows both
  `Pirate_Fighter_Squadron` and `StarViper_Squadron` as orange marks for a Pirates owner without
  a lobby slot; `StarViper_Team` omits the flag while its craft types author Yes. The remake admits
  one identity when any current live member type permits radar, retaining the leader's fog
  admission. A team-only permission with all member types hidden remains an unverified mod
  case, recorded in the data-assumption audit. The remake uses the loaded team type with the
  squadron's colour, selection and identity once, suppresses its craft identities, and leaves
  dead, docked and empty teams out.
  The debug-build creation and radar-accessor caller audit (MMH-E01/02, 2026-11-18)
  confirms that the `Squadron` purchase/dummy type is separate from the created team:
  its own `Is_Visible_On_Radar` value is not copied or consulted for that runtime
  identity. This no-effect finding concerns ordinary purchase/team creation; directly
  instantiated `Squadron`-typed map objects are outside this audit. The created
  `Container` type's effective `Radar_Icon_Name` and `Radar_Icon_Size` already feed
  the minimap style reader and renderer. Inherited values and explicit overrides
  apply there; an empty name takes MM-16's point path rather than a textured quad.
  The exact upstream member exclusion in the original is unverified; the squadron identity count
  follows the owner's observed presentation. Member deletion makes the first remaining member
  the leader for this presentation path.

- MM-16 (MME-14, debug build). An explicitly empty `Radar_Icon_Name` plots a point; an omitted
  name retains the default textured icon. `Radar_Blip_Size` defaults to 2 and is truncated to an
  integer. Only size 2 writes a 2-by-2 pixel block; every other size writes one pixel. The point
  starts at the truncated projected texture coordinate (top row first), with its extra row and
  column clipped at the radar edge. A centre at the right or bottom edge is outside. Point size
  is independent of world-camera zoom. Points keep the owner/selected colour and the ordinary
  radar visibility gates; their layer is below textured icons.
- MM-17 (MME-15, debug build). `Radar_Draw_To_Scale` defaults to No. When No, a textured icon
  uses `Radar_Icon_Size`, irrespective of `Radar_Icon_Scale_Space`. When Yes, its world bounding
  box half extents are multiplied by `Radar_Icon_Scale_Space` (default 2) and projected to the
  radar frame. A model-free team uses that scale itself as its X/Y world half extent around
  the member mean, independently of member spread. Facing and icon rotation retain MM-08.
  A textured ordinary-unit icon requires a composed model, even at fixed icon size and in
  replay or revealed views. A populated model-free team uses its member route instead;
  an explicitly empty icon name still draws a point without requiring a model.
  Model absence comes from a known composition placement, independently of its current
  visibility or pick box. Missing population or placement information preserves admission.
  The stock Team authors scale 200 but no draw-to-scale override, so that value alone does not
  justify resizing its default icon. The two newly supported tags `Radar_Blip_Size` and
  `Radar_Draw_To_Scale` have no authored occurrences in the pinned FoC inventory, hence no
  registry rows; existing icon-name and space-scale consumers record application.

- MM-18 (debug build; XML; owner playtest). `Last_State_Visible_Under_FOW` admits a
  remembered identity and `Initial_State_Visible_Under_FOW` makes its initial model known
  before sensor discovery. Such an identity belongs on the minimap even when no unit has
  revealed its location. The viewer stores the battle-start type, owner and transform for
  initially known build pads when a composed model exists; this radar copy does not require
  a world mesh to have been drawn. Start identities come from the immutable battle setup,
  so later spawns/respawns and hidden changes before the first rendered frame supply no new
  initial ownership or position. The model-slot lookup is read-only.
  Subsequent hidden changes do not refresh it. Observation replaces the initial values,
  and the existing remembered-object lifecycle retires knowledge when appropriate.
  This is separate from `Visible_On_Radar_When_Fogged`, which retains MM-12's live gates.
  Capture-point memories are Neutral grey regardless of current ownership; visible live
  capture points retain the owner/progress rules of WNO-43. Other memories retain their
  stored owner colour. The new initial-copy route is limited to the data-defined
  `TACTICAL_BUILD_OBJECTS` build-pad category; other initial-known categories remain pending
  a runtime witness and continue to need an observed retained model for radar submission.
  Stock types carrying both memory flags are:

  | Effective type | Source | New initial-copy admission |
  |---|---|---|
  | `Mineral_Extractor_Pad` | `SpaceBuildablesSkirmish.xml` | Build pad; retail fog-on Coruscant witness |
  | `N_Orbital_Construction_Pod` | `SpaceBuildablesSkirmish.xml` | Restricted: non-build-pad witness pending |
  | `Skirmish_Merchant_Dock` | `SecondaryStructures.xml` | Restricted: non-build-pad witness pending |
  | `Skirmish_Hutt_Asteroid_Base` | `SecondaryStructures.xml` | Restricted: non-build-pad witness pending |

  The Hutt skirmish variant inherits `Is_Visible_On_Radar=Yes`,
  `Visible_On_Radar_When_Fogged=true` and `i_radar_station1_p.tga` from
  `Hutt_Asteroid_Base` in `SecondaryStructures.xml`; the variant does not override them.
  This settles the live radar permission source without claiming an initial-memory witness.
  Ordinary skirmish starbases author last-state Yes and initial-state No, so they need
  discovery. Field/storm/nebula types remain environmental layers, never ordinary blips.
  The rule uses effective inherited data, including mod overrides, without a type-name list.

- MM-19 (debug build static collection and textured radar geometry; object XML). A radar-visible
  `In_Background` object with a nonempty `Radar_Icon_Name` is collected separately from live
  unit icons, unless `Radar_Register_As_Foreground_Object` is set. Field, storm and nebula
  types use WHZ-72 instead. At collection, the object's position is transformed by the tactical
  camera orientation with the camera located at the space map bounds' centre. Its quad uses
  the model bounding box's Z half extent on both axes, multiplied by `Scale_Factor`; the
  command-bar atlas supplies the icon. It is white and drawn over the background colour but
  beneath fog, hazard and grid layers. Collection is static, not a fog-gated live unit pass.
  The remake uses the centred declared map bounds as its reference centre, following its existing
  map-bounds policy (WDF U-02); unusual maps whose retail bounds differ remain unverified. A stock
  Coruscant debug-build observation reads the background planet at the TED position before
  `Layer_Z_Adjust`; the radar copy and the scene's model transform both use that authored position
  (space-movement LZ-05). Other background creation paths have not been independently observed.

## Cases

- K-1. The M2 Coruscant start, Rebel local player: the Rebel station and fleet blips in the Rebel
  lobby colour top left, the camera trapezoid around the start view, the rest of the square fogged
  blue; enemy units show only when a Rebel sensor sees them.
- K-2. A left press at the minimap's centre moves the camera to the square's centre; a slow drag
  shorter than 12 pixels moves it once, a longer one follows the pointer.
- K-3. `--eawr-live-reveal on` (project policy, matching [space-fog-presentation.md](space-fog-presentation.md)
  FW-14): the minimap's fog layer draws nothing, agreeing with the world's fog plane, while the fog
  cells and revealers it reads are unchanged (the live session's sensor content stays untouched, live-session reveal override).

## Unverified / fidelity list

- Exact live-versus-memory overlap during asteroid-base hide/fade transitions remains UN-04;
  initially known build-pad radar identities follow MM-18. Other Neutral object admission beyond the build-pad category remains open; background-scene
  icons follow the separate MM-19 path.
- A mod combining initial fog knowledge with `Radar_Draw_To_Scale` needs model bounds before
  the first visible pose; the initial radar copy currently has bounds only when a posed box
  exists. Stock initial icons use fixed sizes, and the stock inventory authors no draw-to-scale
  override (MM-17).

- Fog reads the local player's fog cells that the live session publishes with each tick (world fog rendering, the
  grid of [space-visibility.md](space-visibility.md) V-11 to V-19): a texel is fogged where its cell
  is zero, so it lingers and is quantised as FoC's is, and it matches the fog drawn in the world
  ([space-fog-presentation.md](space-fog-presentation.md) FW-08). A battle without fog rules falls
  back to the local team's current sensor circles.
- The opaque background (MM-14) covers the shell's radar scan lines, as in the retail stills.
- `Radar_Rotate_Icon`'s quarter turn direction is unverified (no M2 type uses it).
- The stock team's retail size/style remains an open visual comparison (legacy EAWR-1369); its default
  textured icon must not be replaced with guessed points or unconditional space scaling.
- Damage flashes, reinforcement and
  shield range icons
  and the double click's tether release are not drawn.
- The world square follows the project's camera bounds, not FoC's own space camera bounds.


Beacon presentation: the authored radar event plays for its data-defined duration; its animation
is sampled at 30 samples per second, a project presentation choice, and repeats its sampled cycle.
The added sender-coloured ring uses 32 segments, 3 pixels of padding and a 2 pixel stroke; these are
our presentation choices. The beacon icon is 1.5 times its authored size during its first
two seconds, also a project choice. Its additive fade shares the wall-time TM-08 half-second waveform.

Unit death activates the authored `Default_Unit_Die` radar event at the unit's
last position when the local player's fog does not cover it. The model, scale,
duration and single-instance policy come from `RadarMap.xml`; the event shares
the ordinary radar-event layer, below the protected beacon layer.
