# Space skirmish selection

Project lobby and camera policy requested by the owner in space-skirmish map selection. These rules
describe project choices; existing starts still apply SK-01 to SK-24 and
space-movement PL-01/PL-03. No new claim about original-game behaviour is made.

- **SC-01:** The local selectable lobby has two to eight occupied rows, bounded
  by authored map capacity (WSS-08). Open rows have no player record. Team
  bounds use authored start positions rather than capacity; at least two
  homogeneous teams are required, and opposing teams may use the same faction
  (WSS-17/18). Unused markers remain unused. The default
  map, factions, teams, controllers, fleets and seed are the unchanged M2 fixture.
  Explicit options replace the requested values and bind the selected map's
  actual SHA-256. Only the M2 fixture itself, started without a map option, requires the stock Coruscant hash; a mod's own
  `_mp_space_coruscant.ted` is a map like any other.
  Lobby factions must author `Is_Playable`; the existing station and spawn
  selection validates their team markers and station candidates.
  Explicit CLI fixtures may retain arbitrary human seats and player IDs; the
  local screen fixes the host to row one and permits only AI or Open elsewhere.
  Both paths enforce capacity, authored start range and team homogeneity.
  Explicit map paths may use any stem under `data/art/maps/`; the space battle
  kind comes from the header, following WSS-03 rather than a filename prefix.
  Selectable sessions extend the pinned unit-table inputs only for missing
  selected fleet, faction free-force and station-candidate types, using the
  existing validated loader and its craft/hangar/projectile dependency loading.
- **SC-02:** Without a camera XML, the live camera uses the map's declared
  extents centred on the origin as project target bounds. Its target is the
  mean XY position of the local player's starting free units and fleet placed
  from that player's selected spawn by PL-01/PL-03 (the spawn itself for an empty
  fleet), clamped to those bounds, at battle-plane height zero. It starts at
  the authored `Distance_Default` x 1.2 (owner deviation, stock 1200) (legacy EAWR-348) and XML `Yaw_Default`, with the same owner policies as the
  Coruscant live camera. Explicit camera XML and fixed capture poses retain
  precedence. This is project framing, not an original-game opening-camera rule.

The map census resolves TED placement CRCs through the effective FoC XML.
`Is_Asteroid_Field`, `Is_Nebula` and `Is_Ion_Storm` identify authored hazards;
`Space_Obstacle_Radius` and `Space_Obstacle_Offset` describe their volumes.
Selection does not wire these simulation behaviours: asteroid fields are
drawn by the existing map population, without field collision or damage;
nebulas and ion storms are classified but not drawn or simulated. Mine
effects remain outside this change; no placed mine type occurs in the checked
space skirmish maps. `Mineral_Extractor_Pad` is an economic object, not a mine.
The map-by-map list is in the viewer README.
