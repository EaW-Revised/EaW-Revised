# Live land view

The viewer accepts `--eawr-live-session skirmish` on a land map with
`--eawr-populate`, explicit human lobby slots, and optionally
`--eawr-land-bindings <json>` (without it the authored adapter supplies the gates). Select a member to select its squad; right-click
terrain to move it and press the bound stop key to stop. `--eawr-live-player`
chooses the local human seat. Standalone play uses that player's published
[land fog](behaviour/walks/land-combat.md) for the ground and the player's
visibility mask for units and orders. A right-click on unseen ground issues
a move even when an enemy stands there. The developer flags
`--eawr-live-reveal on` and `--eawr-no-fog` expose the full view without
changing simulation sight or weapon targeting. Network admission remains separate.

Interactive land battles create the land camera automatically; no camera XML
argument is needed. The project camera policy centres the existing land XML
pose on the local player's prepared starting units and uses the terrain extent
as its bounds. The root viewport follows the window, including content scaling
and later resizes, and picking uses the same camera dimensions. Fixed capture
runs retain their pinned viewport and camera identity.

The start uses the authored overload of `build_land_start`. Company members,
formation spacing, footprints, movement-class memberships and effective
locomotion come from the mounted land tables through the
[land content adapter](behaviour/land-content-adapter.md). The JSON file supplies
the adapter's remaining external inputs and has no physical-profile overrides.
There are no stock-unit or permissive-mask runtime defaults.

The input format is `eawr-land-inputs-v1`:

| Field | Value |
|---|---|
| `format` | `"eawr-land-inputs-v1"` |
| `unverified_passability_bits` | Optional override for synthetic maps. Omit it for the fixed terrain bits used by menu starts (WLPA-01). An override maps each name to a distinct unsigned single bit and must include `Clear` and every nonzero membership in the movement-class table. |
| `collision_class_order` | Object mapping authored collision-class names to independent unsigned ordering values; these are not terrain bits. LR3-10's external gate remains explicit. |
| `contacts` | Array of complexity quota, reset interval, prediction seconds and minimum prediction distance. These are explicit service inputs, not measured retail defaults. |
| `capacities` | Array of `[player, last_known_capacity]` pairs, with one distinct entry per occupied seat. The menu adapter uses the unverified constant 50 (`unverified_last_known_capacity`), not a measured retail value; its contacts use the named `unverified_contact_*` constants. |
| `occupations` | Array of objects with `object`, `primary_passability`, `secondary_passability`, `primary_cells` and `secondary_cells`. An explicit empty array supplies no static occupations. |

Keep binding files under ignored `out/`. The adapter incorporates these inputs
and the authored profiles into land content identity. The GPU fixture uses
the map bits and supplies its own collision order and contact settings.
Walk-transition objects retain the adapter's
animation-completion gate; this view does not fabricate clip completion.

Land model slots share the existing model upload, skin pose, fade and death-clone
operations. They use land asset tags and the L1 terrain height field. Picking
intersects that field, including shallow rays across multiple cells. Member
ownership and transforms come from immutable tactical publications. The live
adapter captures the actual startup member-to-squad roster before launching the
simulation thread, so partial creation and split squads retain their real IDs.
Presentation changes no canonical state or headless movement rules.

The existing land camera configuration remains available through
`--eawr-map-camera-config`. A fixed view can use `--eawr-map-target`,
`--eawr-map-zoom` and `--eawr-map-yaw`. Reports include `land_live.pose_trace`
with member/squad IDs, ownership, positions, yaw, drawn-model status and the L1
ground height. Trace rows are bounded and recorded only when a report is
requested. The usual live capture ticks and headless hash comparison also work.

### Boarding and unloading a carrier

In standalone land skirmish, select an eligible squad and right-click an
owned carrier. Select the carrier alone and right-click the specific vehicle
carrying the squad to unload everyone aboard. A moving carrier brakes first.
The squad waits inside until the exit is open, then its members can be picked
and moved again. An empty repeat issues no order. A click on one passenger's card,
beside the host's own card, releases only that squad or unit. These are the project's
[LC-97 to LC-99 controls](behaviour/walks/land-combat.md). Paid reinforcements
use a separate landing sequence.

`LandLiveGpu.test_naboo_juggernaut_board_unload_and_move` uses a temporary
Empire starting roster with one stock infantry team and one Juggernaut. It
compares an uninterrupted drive with an unload click during the same drive.
The recording identifies the squad roots and the physical host. Member poses
and submitted models show which troops disappear and return. At step one,
the case requests the picture for presented tick T at T + 1 to account for
viewport readback.

`LandLiveGpu.test_garrison_cards_release_one_occupant_and_sound` boards a squad and
then Darth Vader, who forms no team. It checks the order and type of their cards,
releases Vader by his card and counts the garrison sounds.

## Starting a land battle from the menus

Build option `EAWR_ENABLE_LAND_SKIRMISH` (default OFF in every preset, including `base`, the Windows MSVC/clang presets that CI and the pool use, and
`ninja-release`; the one dev preset `dev-land` turns it ON, or pass `-DEAWR_ENABLE_LAND_SKIRMISH=ON`; the pool viewer build
always passes the value explicitly, ON only when `tools/offload/viewer-land-skirmish.flag` exists) turns on land in the skirmish setup and the LAN lobby. With it OFF
both screens list exactly what they listed before.

- **Skirmish setup:** the Land game type is selectable; it swaps the map list to the land maps
  (`land_setup_maps`, shown beside the space maps by `setup_domain_maps`). Start carries
  `FixtureOptions::domain = land`, and the viewer starts the same live land session as the command line. Land has no AI
  yet, so every occupied row starts as an unattended human seat (the opponent rows keep their faction and team). The
  session builds its land content from the authored adapter (`authored_land_content_inputs`: explicit unverified
  passability bits and collision order derived from the loaded tables); `--eawr-land-bindings <json>` stays an
  override. Choosing a land map does not overwrite the remembered space choices.
- **LAN lobby:** the Land host game type is selectable and lists land maps; the setup carries the land domain. A
  land LAN start stops with "Land battles over the network are not supported yet."
  (the typed `land_unsupported` refusal of the setup codec covers a land offer that reaches a peer).

## Land battle audio

Interactive land skirmishes use the shared [battle audio](behaviour/battle-audio.md)
players, saved mix levels and voice pool. Captures default to muted output.
`--eawr-audio off` and the rig mute keep Master silent while the upstream buses
continue mixing. The land report's `battle_audio` object records the listener,
land spatial settings, music streams and bus levels. A cue request alone does
not establish that the mixer produced sound.

The Begin screen holds battle playback. The loading hint can play while waiting.
Once play starts, the camera drives the listener using `Audio_Land_3D_*` from
`audio.xml`. Pause holds speech and pausable effects while music keeps playing.
The local faction supplies the ambient and battle lists. A shot involving the
local player or allied community property starts battle music and resets the
quiet interval. The interval uses `Music_Land_Battle_To_Ambient_Peace_Seconds`
and advances with the presented logical ticks ([LC-69](behaviour/walks/land-combat.md)).

The current selector policy tries the selected map environment record name,
then an explicit `Land` list. The separate terrain selector is unresolved.
When neither matches, the viewer reports the fallback and uses the faction's
first paired land lists in source order, or the first available land list if
none are paired. It excludes `Space` and `Galactic` rows. The chosen selector
appears in `music_environment`. No music state enters the simulation or replay.

## Land movement debug overlay (F4)

Diagnosis aid for pathing reports; it changes no gameplay and is **off by default**. Press **F4** in a land battle (the key
beside F3, the performance overlay) to toggle it. It draws the local player's squads
(all squads under developer reveal) over the terrain and through models:

- a white cross at the order target (the last path node) and the path as a polyline (walked part dimmed), with a dot on the
  node the squad is walking to and a line to it;
- a cross at the squad root and, for each member, a dot at its slot target (`parent position + axis * slot`) with a line from
  the member to it; a member on its own terrain detour (WLPA-69) draws that detour in blue;
- colour per squad state: **yellow** turning in place, **orange** yielded, **magenta** lagging (a member trails the root by more
  than rear extent + 2, the WLPA-30 slow-down), **blue** a member on a detour, **green** moving, **grey** idle.

The overlay reads a read-only copy (`LiveSession::land_overlay`, built by `build_land_overlay` in
`include/eawr/platform/land_debug_overlay.hpp`) under a try-lock; nothing flows back into the simulation.

The same patch writes one stderr line (godot.log) per rows re-map and per turn-in-place change, with no effect on state, hash
or replay (`set_land_move_trace_sink`; the commit only reads values and calls the sink):

```
EAWR land-move tick=120 squad=7 remap heading 0.2500 -> 0.3100
EAWR land-move tick=96 squad=7 turn-enter reason=new-order-from-standing heading 0.0000 -> 0.0000
EAWR land-move tick=97 squad=7 turn-retarget reason=re-order heading 0.0000 -> 0.0000
EAWR land-move tick=101 squad=7 turn-exit reason=heading-reached heading 0.0100 -> 0.0450
```

The console's `collision` and `navmesh` commands draw the collision bodies and the path grid beside it
([battle commands](debug-console-battle-commands.md)).

Re-maps are limited to one line per squad per 5 ticks (the next line reports how many were suppressed).

## Calling a bought company down (legacy EAWR-7190)

A company bought at a land factory waits in the reinforcement list (the pane the reinforcements button opens), as the retail
capture showed (legacy EAWR-7048). The player calls it down like in space: open the pane, press the entry and drag it onto the ground,
release to drop.

- While the entry is dragged, the cursor asks the simulation whether the company may land at the point under it
  (`reinforcement_point`) and shows the landing-point pointer or the cannot-move pointer. On land the answer is the land rule:
  the cap has room for the company and the whole company fits at the point with every member inside an allied reinforcement
  point's enabling radius and outside every enemy prevention radius (LC-43..46). The query only reads the completed world: it
  keeps nothing, draws no random number and changes no state, so it does not touch the save, the replay or the land state
  version. The company always lands under the player's own reinforcement facing (LR-FACING), so the pane's rotate wheel does
  not change a land drop.
- The legal ground is marked at every reinforcement point allied to the player (LDZ-01 to LDZ-04 below).
- How the original draws the dragged company was not captured.
  The dragged company uses private member-model clones and the shared good/bad colours from GameConstants.
  Project choice, retail capture pending (legacy EAWR-7210): member layout uses authored formation geometry, each clone
  stands at its terrain height, rotation follows the shared space preview and an illegal spot uses the bad colour.
- Releasing always sends the Reinforce command: the simulation alone admits or refuses a land drop. A refusal comes back as the
  simulation's own reason (`invalid_position`, `no_population_room`, `not_in_pool`, `cannot_produce`, `battle_decided`) and the
  open pane shows a plain label of that reason under the population for four seconds. An accepted drop takes the company out of
  the list; it lands after the reinforcement delay and the landing clip (LC-51).

### The marked landing ground (legacy EAWR-13089)

| Rule | Behaviour | Evidence |
|---|---|---|
| LDZ-01 | Every reinforcement point allied to the local player is marked while the player's reinforcement pane is open, whether or not a company is being dragged, and while the player's own retreat runs. It follows ownership: a point that changes hands gains or loses the mark. We refresh ownership once a second of game time. | debug build; original capture on Bespin, pane open without a drag (retreat not captured) |
| LDZ-02 | The mark is a square of twice the point's `Reinforcement_Enabling_Radius` around the point, laid on the ground's own vertices, 0.1 above them, and drawn as part of the ground. The art is projected straight down, so the circle keeps its shape seen from above, bends over a cliff, and is hidden by whatever stands in front. It is never drawn through models. | debug build, data; original capture on Bespin: the platform wall cuts the circle where the ground falls away |
| LDZ-03 | The art is `Texture_Name` of the material that the point's type names in `Reinforcement_Region_Blob_Name` (`ShadowBlobMaterials.xml`), untinted, with that material's `Render_Mode`. The stock circle lies just inside the square: its outer line is at 0.94 of the enabling radius, with two fainter lines inside it. | debug build, data; original capture on Bespin |
| LDZ-04 | A type that names no material, or whose texture does not resolve, is not marked and is listed in the report (`land_live.deploy_zone.unresolved`). Project choice: what the original shows then is not captured. | project |

Before this the mark was a line loop at the enabling radius that ignored depth. On stock Bespin the ground falls from 234 to about 70
under the platform edge, inside two of the four circles, and the loop showed that fall through the platform.

Two differences remain. The original darkens the circle where a shadow falls on the ground; ours keeps its full brightness there. The
original also lets the marked point's own model pulse slowly; ours does not.

### Landing transports in the live view

The standalone viewer requests landing status only for its local human lobby seat.
The simulation thread filters by owner before publishing `LiveLandMotion`. Allies,
other players and watched sessions get no private status for that seat, even with
map reveal. The copy omits the global arrival sequence and passenger IDs.

At the whole presented tick, `bind_landings` pairs each record with the matching
company's loaded `LandLandingData` (LR5-02). The viewer borrows that binding for
the current sample. A missed tick, a removed arrival or missing transport type or
model path yields no corresponding sample. The point, facing and transport Z come
from the simulation. Z currently includes terrain and hover offset only.

Waiting has no model on screen. From descent through departure the viewer
tests the landing point in the owner's fog grid for that tick (LR5-08).
Missing or mismatched fog hides the transport. Whole-map sight and developer
reveal still respect the private feed. This point test is a presentation
choice pending retail comparison. The model grants no sight and never enters
the selection, roster or order paths.

On first visible use, the land scene loads the variant's model and first
LAND and TAKEOFF clips from mounted content, respecting the land animation
override and owner colour. Simultaneous copies reuse the assets with
independent poses. The viewer omits the slot on removal or loss of sight
and reuses it on later arrivals of that type. Unsupported models or clips
get no substitute animation.

The landing and takeoff sounds are the `AnimationSFXMaps.txt` rows of those two
clips. Every motion tick records the part of the clip it played, so a skipped
frame loses no sound, and the same fog test as the model decides who hears it.

Simulation frame N first appears at completed tick N + 1. The viewer samples
the fractional time since that tick at the clip's own frame rate. During
unloading it holds the stored LAND endpoint at the playable frame count.
TAKEOFF starts on its own phase clock and plays once. The simulation decides
when each phase ends, including the final unload wait.

With a report requested, `land_live.landing_trace` records up to 8192 bound rows
in presentation order. Each carries the completed tick, owner, company type ID,
resolved transport and model path, creation and phase start frames, phase length
in logical frames, unload hold deadline, deployed group count and authored clip
frame counts. The latter can differ from logical lengths. Phases follow
[LR5-05..18](research/land/R5-transport-dropin.md) in order, with absent clips
skipped by the simulation. Phase 0 is hidden waiting, 1 landing, 2 unloading
and 3 departing. The deadline applies only during unloading.

`submitted` means a hull piece reached the submitted snapshot. It cannot
establish pixel visibility. `position` and `yaw` give the model's source-world
root (the published pose when hidden). `presented_tick` includes the fraction.
Submitted models report `submitted_model`, `clip_path`, `clip` (land or takeoff),
`clip_frame` and `clip_fps`. Hidden rows have an empty clip and null sample and
rate. `land_live.transport_last_submitted_tick` tracks any transport hull,
even after the last phase row, and stays null if none was submitted.

Members continue to use their published roster and control state. Retail
appearance, exact frame sampling, bounds-based height, rollout, dust, sound
and visibility remain unverified under R5-U01.
