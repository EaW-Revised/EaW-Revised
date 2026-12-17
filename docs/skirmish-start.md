# M2 skirmish start (tick zero)

Pinned skirmish startup (legacy EAWR-67). `eawr::skirmish`
(`include/eawr/skirmish/start.hpp`) builds tick zero of the pinned FoC space skirmish
([m2-skirmish.md](../plan/phase-2/m2-skirmish.md), SK-01 to SK-24 and SK-30 to SK-36) as a
[tactical setup](replay-format.md#tactical-replay-format-v2). It reuses the FoC space-unit tables
(`eawr::units`) and the tactical world, commands and replay v2 `TacticalSession`. `read_start_inputs` reads the map and the XML facts
from a mounted FoC view; `build_start` is a pure function of those plain inputs.

## Fixture

`m2_fixture()` pins the map `data/art/maps/_mp_space_coruscant.ted` by SHA-256 (SK-01), slot 1
Rebel human on team 0 and slot 2 Empire AI on team 1 (SK-10), the lobby defaults pre-built base
and free starting units (SK-20, SK-21), the SK-22 fleets, and seed 67. The replay header's content
identity is the unit-table identity ([unit-data.md](unit-data.md#content-identity)).

## Start rules

- **Players.** A lobby slot is player `slot`, on team `team`, with the command flag. Its faction
  and type IDs are the CRC-32 of the ASCII-upper-cased name, the hash TED placements use for
  object types (`assets::object_type_crc`). Slot k takes the k-th `MP_Color_*` constant of
  `gameconstants.xml` (SK-12). The colour is census data, not tactical state.
- **Markers.** The k-th lobby player of team t, in slot order, takes the k-th
  `Team_tt_Spawn_Point_Marker` in retail marker search
  order (SK-11). Retail links each new object at the head of its object list and a marker search
  walks that list, so the search meets the map's markers in reverse TED record order (FoC debug
  build symbols; the Rebel start in the retail capture). M2 uses only k = 0: records 48 and 52
  for the Rebel, 54 and 57 for the Empire. A marker may carry roll or pitch (mod maps do,
  e.g. Alliance at War's `_mp_space_kuat` stations at 350, 350, 0); a company on a spawn marker
  keeps the yaw and the census lists the dropped angles, as for map objects.
- **Station (SK-20, WSS-61).** Each `Team_tt_Space_Station` marker becomes one
  station owned by the first occupied player of that team. Its
  `Marker_For_Specific_Object_Type` entry whose `Affiliation` names the team's
  faction is placed on the marker with the marker's whole facing (FoC debug build: the
  marker replacement creates the station from the marker's position and facing triple, as the
  campaign station does, WGT-09), Rz(yaw) Ry(pitch) Rx(roll). Teammates use the allied station
  and retain separate credits, population and production queues. A player beyond
  its team's spawn-marker count keeps its account but has no spawn marker or
  starting fleet: no reuse or fallback placement occurs (WSS-54, SS-OV01–04).
  Standalone special-weapon sources are still created per playable player,
  independently of those markers (WSW-01, SS-OV05). Station count and per-team
  spawn count do not limit lobby team size; setup rejects a roster beyond total
  authored map capacity with a diagnostic before Start. Three or four independent teams require three or four
  authored start positions respectively; stock space maps have at most three.
  A team whose map has no `Team_tt_Space_Station` marker starts without a pre-built station, with a
  load note (EAWR-LOAD-0460) (legacy EAWR-10092); the start is not refused. A mod's wave map spawns its
  own bases from its script.
- **Other team structure markers (SK-20b).** A structure-marker-class object named with the team prefix that carries
  its own `Marker_For_Specific_Object_Type` list is replaced the same way as the station marker, whatever its name: a
  mod's `Team_tt_Space_Research_Station` and `Team_tt_Space_Defence_Station` are examples (Thrawn's Revenge places both
  on its space skirmish maps; stock space maps place only the Space_Station marker). A plain marker-class object that
  happens to carry a list is not replaced. Each is replaced once, by the candidate whose `Affiliation` names the
  faction, for the team's first occupied player, after the Space_Station ones; markers of a team with no occupied slot
  stay as they are. The unit is an ordinary station-role object (its own `Victory_Relevant` and tags apply). Evidence
  (debug build): the skirmish ownership pass visits the structure-marker class only, requires the `TEAM_%02d_` name
  prefix and reads each marker's candidate list through the candidate-by-index reader, the only reader of that list in
  skirmish; the starting-forces pass for skirmish places companies only. Unverified: the exact choice when no candidate
  names the faction (this rule leaves the marker unreplaced, the least visible outcome), the order across different
  marker names (only the relative order of the Space_Station markers is kept from SK-20; the rest follow reverse map
  record order) and the markers of a team nobody plays. Like the Space_Station marker's, every candidate type of the
  slot factions must load: the dependency closure names them before start, so a candidate type this content cannot load
  refuses the start; only a direct `build_start` call with a partial table reaches the "not loaded, stays unreplaced"
  branch.
- **Companies (SK-21, SK-22).** The faction's `Space_Skirmish_AI_Default_Forces`, then the fixture
  fleet, each with the marker's yaw on the first free point near the spawn marker, in that order
  (non-overlapping starting-unit placement, [space movement](behaviour/space-movement.md#placement-597) PL-01 to PL-07: rings around
  the marker up to 2500 units; the map objects, the stations and every company placed before
  block). A squadron company is its squadron's team container, at the centre of its craft; its
  craft follow the map objects (below) in the entity order, and each craft is placed by its own
  search (space-fighters FC-02).
- **Map objects (SK-04).** Every placement that is neither a marker (`Is_Marker`, the `Marker`
  element) nor a `SpaceProp`-family element (`SpaceProp`, `SpaceProp_*`) is a map object on its own position and yaw, owned as the next rule
  says. A map object with roll or pitch keeps its yaw alone (the Euler order is unresolved,
  [asset-formats.md](asset-formats.md)); the census lists the dropped angles. The capture points
  stay inert (SK-32): rules v1 has no capture system.
- **Retail map-object ownership.** Evidence IDs OW-E1 to OW-E8 are FoC debug-build and
  FoC XML readings kept with the private research notes. A TED owner index is an editor player index: the
  editor makes one default player per faction in faction order, so the index names the faction
  `scene::faction_order` gives it, and an index past the factions names the Neutral one
  (OW-E1, OW-E2; AU-70). The skirmish players are the lobby slots, then one player without the
  command flag for every faction that is not `Is_Playable` and has
  `Create_Player_In_Multiplayer_Games`, in faction order (OW-E3). Each such player takes the
  next free player ID and its own team; retail puts them on no team (team âˆ’1), and the remake
  keeps separate teams (fidelity list). Then each map object is decided on its own:
  - an object of a playable faction (FoC: Rebel, Empire, Underworld) is deleted;
  - an object of a non-playable faction goes to that faction's player;
  - without such a player, a decoration that is not discardable (`Is_Decoration` yes and
    `Is_Discardable` no; retail's type defaults are no and yes, OW-E4) goes to the Neutral player,
    the player of the first `Is_Neutral` faction (OW-E8);
  - anything else is deleted.

  Retail visits the objects in object-list order and defers every deletion and owner change to
  the end of the pass, so no outcome depends on the order; tick zero keeps TED record order.
  The flags are read as retail reads booleans (true for `1` or a value starting with Y or T;
  an empty value or `TBD` keeps the default; AU-80 to AU-82). In FoC, Pirates, Neutral,
  Hostile, Sarlacc and Hutts get players (OW-E6). The census lists deleted map objects under
  `removed_map_objects` with the reason (`playable_faction` or `no_player`).

  On Coruscant the map owners are Neutral (index 3) and Hutts (index 7, the eight resource
  containers), both with players, so no object is deleted: the players are 1 Rebel, 2 Empire,
  3 Pirates, 4 Neutral, 5 Hostile, 6 Sarlacc and 7 Hutts, the pads, dock and gravity well
  belong to player 4 and the containers to player 7. That matches the owner's play
  observation: the containers are Hutt-owned, orange on the minimap, destructible neutral mines
  (RO-2, the resource-container ownership capture).
- **Entity IDs** count from 1: the lobby players in slot order (station, then companies in list
  order), then the map objects that stay, in TED record order, then every squadron company's
  craft in company then `Squadron_Units` order (role `craft`).
- **Transforms.** Positions are the TED binary32 values converted exactly to Q24
  (`scene::fixed_from_binary32`). The rotation for yaw y degrees is the Q24 quaternion
  `normalize(0, 0, sin h, cos h)` with h = `wrap_turn(y / 720)` turns.
- **Heights (SK-05, per-unit flight height).** Every company, station and squadron craft created on a marker is raised by
  its type's `Layer_Z_Adjust` over the point it is placed on (a company or craft over the free
  point the placement found on its marker's plane); a squadron's team container is not ([space-movement](behaviour/space-movement.md#heights-666)
  LZ-01, LZ-02). A map object or authored force stands at the position its map record stores, which already holds
  its height (LZ-05). The census lists the positions.
- **Economy (SK-30, SK-31, WSS-52, station purchasing).** Each lobby player starts with the selected match credits (`MP_Default_Credits` supplies the default, stock 6000),
  earns its station's income, builds at its station and has its faction's population cap; the
  census states them per player. The pinned tick-zero state (`sim_headless --skirmish m2`) is
  built without them; a session given the economy rules (`skirmish::economy_rules`,
  [space purchasing](behaviour/space-purchasing.md)) carries its ledgers from tick zero.
- **Launches (SK-23, SK-36).** Each spawner's `Starting_Spawned_Units_Tech_0` is census data for
  fighter simulation (`"simulated": false`). Tick zero launches nothing, and reserves are not listed.

## Census and replay

```text
sim_headless --skirmish m2 --game-root <install> [--census-out <file.json>]
             [--replay-out <file>] [--ticks <n>]
sim_headless --replay <v2 file> --hash-out <file> [--census-out <file.json>] ...
```

`--skirmish m2` prints the start (players, colours, units, launches, tick-zero hash) and writes
the census and a replay v2 file that holds the setup alone, `final_tick_count` n (default 0) and
no commands. On a replay-v2 run, `--census-out` lists the same setup from the replay header
alone. Both censuses are `eawr-skirmish-census` version 1 JSON: `tick_zero` (state and snapshot
SHA-256, next entity ID, sensor profile count), the seed and content identity, and per player
and unit the setup fields (`player_id`, `team`, `faction_id`, `commandable`; `entity_id`,
`type_id`, `owner`, `position_raw`, `rotation_raw`). The fixture census adds names, markers,
colours, reveal ranges, `AI_Combat_Power` totals (SK-24) and launches.

`--skirmish m2 --map <map>` loads its unit tables the way the viewer start does (`load_start_tables`): the closure
follows the selected map's placed object types, so the start inputs mark every asteroid field, space junk, nebula and
solid asteroid the map places as a hazard prop (WHZ-01) and the start admits them as map objects; Geonosis lists its 13
asteroid fields, 2 space junk, 1 nebula and 3 `Asteroid Huge` (legacy EAWR-9787). The plain `--skirmish m2` (no `--map`)
keeps the pinned M2 table: the committed recording, its content identity and the replay of it are built against that
table, and the unit-table and start tests pin the same bytes. The viewer's plain M2 start loads the map's closure and
admits 18 more Coruscant props (1 Asteroid Field Large, 3 Asteroid Field Small, 5 Nebula Large, 2 Nebula Large Ion, 3
Space_Junk_Large, 3 Space_Junk_Medium, 1 Space_Junk_Small) than that pin; moving the pin is a separate coordinated change.

`--skirmish m2` creates the session with `sensor_table(tables)`: one `SensorProfile` per unit-table
type with a sensor range, keyed by type ID (space queries and visibility, squadron fog reveal: `units::sensor_range`). That is 12
profiles: the 7 stations and ships with `REVEAL`, the `Y-Wing` craft (the only craft with
`REVEAL`) and the 5 squadrons, which reveal with their team container's range (800; the Y-wing
squadron's container 1000). Squadron companies therefore reveal at tick zero at their own
position. Map objects have none (the tables do not load map object types). The sensor table is content, not
replay data. It changes the snapshot digest and never the state hash, so a replay-v2 census,
which binds no sensor table, has the same state hash and a different snapshot digest.

`tests/skirmish/fixtures/m2-start.eawr-replay` is that replay with 30 ticks. Its tick-zero state
hash is `5819ef0fb0e55a34f26af28b742acea32a4fe446cd922134169ee8e579626cf8`. The CLI test
recomputes it from the header and setup bytes with the frozen `EAWRTST` encoding; with
`EAWR_EAW_GAME_ROOT` the start is rebuilt from FoC data and must write the same bytes.
The recording adds SKSU setup metadata and MTID content domains to the header. These preserve
the frozen setup and tick-zero state; MTID playback verifies installed content and binds its sensor table.
Regenerate it when a start rule, unit-table identity or supported recording metadata changes:
`sim_headless --skirmish m2 --game-root <install> --replay-out tests/skirmish/fixtures/m2-start.eawr-replay --ticks 30`.

## Headless AI battle report

Add `--ai-report-out <file.json> --ticks <positive count>` to a skirmish start to
run the mounted AI and scoring scripts with the battle's economy, fog and victory
rules. Mod starts accept `--mod-root <leaf;parent;...>` and `--map <logical .ted
path>`. `--workers <count>` selects the simulation worker count.

The report has the following stable JSON keys. Counts cover the whole run, rather
than samples of its progress output.

| Key | Meaning |
|---|---|
| `ticks` | Completed simulation ticks. |
| `state_hash` | Final combined world and authoritative Lua state SHA-256. |
| `catalog_type_count` | Registered game-object names in the shared immutable AI type-name index. |
| `catalog_type_bytes` | Retained vector storage and external string capacity in bytes, excluding allocator/control-block overhead. |
| `routed_commands` | Script input entries submitted to the simulation. |
| `accepted_orders`, `rejected_orders` | Counts of the simulation's order acceptance and rejection events. |
| `moved_units` | Distinct entity IDs whose positions changed after their first observation. |
| `shots`, `hits` | Weapon-fired and projectile-hit event counts. |
| `remaining_units` | Entity count at the final tick. |
| `winner` | Winning player ID, or JSON `null` while no outcome exists. |
| `commands` | Object mapping each script command verb to its input-entry count, including entries that were not submitted. |
| `diagnostics` | Array of counted script diagnostics. |

Each diagnostic contains `code`, `message`, `instance`, `thread`, `count` and
`first_tick`. Entries are grouped by the first four fields, so repeated errors in
different script instances remain distinguishable. `commands` and
`routed_commands` count script inputs; `accepted_orders` and `rejected_orders`
describe the later simulation result and need not total either input count.

Optional `--hash-out <file>` writes a CSV with header
`tick,state-hash,world-state-hash`: the completed tick, combined world/Lua hash
and world-only hash. `--replay-out <file>` records the executed simulation commands
for playback without scripts. Ordinary `--replay` hash output uses the world-only
hash domain: compare its `sha256` column with the AI run's `world-state-hash`,
rather than with the combined `state-hash`. Diagnostic reports describe unsupported calls
as well as working activity; a completed run alone does not establish combat.

## Retail comparison

The retail default lobby (Coruscant, slot 1 Rebel, one AI) is captured on the rig with
`tools/validation/p1_capture/Invoke-FocMapCapture.ps1 -MapId coruscant-space -GraphicsPreset Highest`.
Positions are compared on the battle minimap, which maps the TED square âˆ’6100..6100 onto
160 Ã— 164 pixels (`MINIMAP_WORLD` in `foc_capture.py`), about 76 TED units per pixel. A census
position matches when the centre of its minimap icon or blip lies within 2 minimap pixels
(about 150 TED units). With non-overlapping starting-unit placement, the companies spread around their marker as retail's do. Owners and colours are compared by the slot
colour on the unit, station and radar art. The Empire side is under fog in a slot-1 view, and
the SK-22 fleet is not a lobby start (fidelity list).
