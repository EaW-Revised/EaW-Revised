# Battle hint lookups and radar blips (Lua, space and land battles)

Debug-build walk, 2026-11-20, for the tactical hosts' unbound `Find_Hint`, `Find_All_Objects_With_Hint`,
`Add_Radar_Blip` and `Remove_Radar_Blip` (legacy EAWR-7977). The galactic forms of the radar calls
(a planet argument) belong to the galactic story host and are not covered here.

| Rule | Observed behaviour | Evidence |
|---|---|---|
| BHR-01 | A battle keeps one list of hint objects in creation order. An object joins it when its type carries the `HINT` behaviour (map markers, story props and the like). The object holds one hint string, which a map placement stores in its own data chunk and which units created by script or cinematic transports can also receive. | debug build; effective XML (`Behavior` rows with `HINT`) |
| BHR-02 | `Find_Hint(type or type name [, hint])` is valid in a battle only. No argument, a first argument that is neither an object type nor a string, and a type name that does not resolve are script errors. It walks the hint list and returns the first object whose original type is the asked type and, when the second argument is a non-empty string, whose hint equals it without case. A second argument that is not a string counts as absent. No match returns nil. | debug build |
| BHR-03 | `Find_All_Objects_With_Hint(hint)` takes exactly one string (a count or type mismatch is a script error), compares without case against every hint object whatever its type, and returns a table of the matches in list order; no match is an empty table. | debug build |
| BHR-04 | `Add_Radar_Blip(position or object, name)` in a battle takes exactly two arguments. A first argument without a deducible position and a second argument that is not a string are script errors. It adds a permanent blip at that position (tied to the object when one was given) under the CRC of the name. | debug build |
| BHR-05 | `Remove_Radar_Blip(name)` takes exactly one string and removes the blip stored under the CRC of that name. | debug build |
| BHR-06 | A battle script's blip is drawn as the radar's attack-warning marker (the same command bar component, pulsing in alpha and size from 255 down to 0 and back at 1024 per second, size scale pulse/512 + 0.5), and it lasts until removed; one placed on an object follows the object's position. Ours: drawn on the battle minimap with the SND-40 marker art and pulse, kept per name by the viewer. | retail build MIS-E07 |
| BHR-07 | A map's markers and space props are objects of the battle, though never simulated: a backdrop planet is one. `Find_First_Object(type_name)` finds such an object by its type (after the units), at the position the map stores, its height included (its `Layer_Z_Adjust` is not added again, space-movement LZ-05), owned by no player; `Get_Position` and the cinematic keys read that position. A placement that could have become a unit and did not (a force the battle left out) is no object. The hint lookups (BHR-02, BHR-03) see only the hint objects of BHR-01. Stock use: Underworld M09 aims its intro camera at `Find_First_Object("FOREST_BACKDROP_LARGE")`. Our objects of this kind are view rows of the script world: never simulated, saved or hashed. | Retail census (M09 space, 12-04: `FOREST_BACKDROP_LARGE` is created with the map); the left-out-force exclusion: BHR-09; the land props left out are ours (**unverified**) |
| BHR-08 | `Find_All_Objects_Of_Type` lists a map's markers and props with the units: a scan by the marker's type name answers every placement of that type, as the original's markers are ordinary battle objects. Used by a mod's station-reinforcement scripts: `Find_All_Objects_Of_Type("Defending Forces Position")` answers the markers a `Spawn_Unit` then stands its ships at. The rows follow the units of the scan (they are older, RGC-113), newest first: descending reference order (the reverse of the map's record order, hint objects last), owned by no player, so a player filter never matches one. | Mod evidence: Remake 3.5 Revisited's station scripts (83 call sites on marker types) work in the original only if the scan lists markers; the order across units and rows rests on the original creating its map objects before the battle's forces, in record order (**unverified**; a marker type has no units, so only the order between its own rows matters) |
| BHR-09 | A map placement that could have become a unit (no marker) and that the battle start left out (a force of another campaign branch, WGT-121, or of a faction with no player in the battle) is no hint object: `Find_Hint` and `Find_All_Objects_With_Hint` never answer it. The original creates such an object and deletes it at the first frame, before the story script runs, and the hint lookups walk only the live hint objects. Markers (story trigger zones and the like) stay hint objects whether or not they are units. Stock case: the Kessel piracy space map holds an Empire and a Rebel copy of its defences, each tagged `defense0`..`defense2`, `phase0`..`phase2` and `objective`; with the Empire holding Kessel the Rebel copy is left out, and the script's win check waits for every `defense` and `phase2` object to be dead, so a left-out Rebel object answering the lookup kept objective 02, and the win, out of reach for the whole battle. | Debug build (the hint lookups walk the battle's list of live hint objects); retail bench (Kessel piracy at Medium through the corruption route, 12-11: diag shows the map's whole Rebel set, lasers, phase ships and satellite, deleted at frame 0 while the Empire and Underworld sets stay); FoC script (`Story_Underworld_Kessel_Piracy.lua` win check) |

## Remake behaviour

- `Find_Hint` and `Find_All_Objects_With_Hint` read `AiSetup::hint_objects`, a creation-ordered list of type, hint string
  and object identity. An entry answers only while its object is live in the world view. The bindings follow BHR-02 and
  BHR-03 exactly, including every error case.
- **Map hint objects.** The map stores a placement's hint string in an optional hint group beside the object record
  (docs/asset-formats.md, TED placements, with the decode evidence). Battle setup (`skirmish::ai_setup`, which the space
  skirmish, the land skirmish and the campaign battles all use) lists, in map record order, every placement that carries
  the `HINT` behaviour **or** a non-empty stored hint string, with its hint string (empty when none): stock scripts ask for
  story zones and placed units by hint (about three quarters of the literal stock `Find_Hint` call sites name a type without
  the `HINT` behaviour), so BHR-01's type gate alone would leave them answering nil. The original reaches the same objects
  another way: a map record can add behaviours to its one object, and 2,448 of the 2,450 stock records with a stored string
  add `HINT` (docs/asset-formats.md, TED placements); decoding that list instead of keying on the string is open. An entry is
  one of two things:
  - a placement that became a simulation object at the start (a map object or placed force of the same record) is that
    object; it answers while it is live. A campaign battle's script host gets the start's units too, so a story script finds
    the live object (the piracy mission's lure reads its station's hull through its hint);
  - any other (a marker, a story zone) is a hidden **view row** of the script world: referenced inside `hint_object_namespace`
    (bit 62), at its placed position and yaw, owned by no player (id 0, the "none" value; seats start at 1), fully visible, kept
    out of the AI's unit selection, and reachable by the two hint calls, by a type scan (BHR-08) and by every binding that takes
    the returned handle (position, distance, type, validity, owner). A row-only placement without a position has no object.
  A row is **not a simulation entity**: no unit, hash, checkpoint or content digest changes. The hint lookups and the
  type scan reach it (BHR-08); `Find_All_Objects_With_Hint` and `Find_Hint` follow BHR-02 and BHR-03. Saves made before this
  change load unchanged.
- **Orders and markers.** An order that moves to, attack-moves to or guards a marker goes to its point (a marker is never an
  order's target object). Any order that names a marker as its unit or as its target object (`Despawn`, `Hide`, `Attack_Target`
  and the like) is refused when the script command is translated, with a command-unroutable diagnostic: the original acts on
  its marker object, here there is no simulation object to act on. `Teleport_And_Face` to a marker is the exception: the caller goes to the
  marker's point (raised by its own height) and takes the facing the map placed the marker with (TL-10; stock story missions place their units on hinted entry points this way). In-turn ability uses skip a marker (it has no abilities).
- **Fidelity list.** (1) The original's markers are ordinary battle objects: the hint calls and the type scan (BHR-08) list them, but the order
  across a type's units and rows is ours (units first). (2) Orders on a marker object itself are refused (above). (3) The owner of a marker is "no player"; the
  original's marker ownership by the placement's owner index is unverified. (4) Only the generic `Behavior` list is read for
  `HINT` (every stock and mod type declares it there). (5) A row-only placement without a position (the map loader skips those)
  has no hint object. (6) Script-spawned hint strings (`Spawn_Unit` hints) are still not recorded. (7) The widening to any
  non-empty stored string and the field-to-hint mapping (docs/asset-formats.md) wait for a debug-build check. (8) A marker row keeps only the
  placement's yaw: a marker placed with pitch or roll would give `Teleport_And_Face` the yaw alone, where the original's object keeps all three angles.
- `Add_Radar_Blip` and `Remove_Radar_Blip` check their arguments like BHR-04 and BHR-05 and, in a battle, stage one presentation request per call (OPC-11 in object-presentation-calls.md); the viewer keeps the blips outside the simulation state. The viewer draws them on the battle minimap (BHR-06). A galactic plan host records a diagnostic of kind unsupported-API per call, since it has no battle radar. Ground-only behaviour is not separated here: both calls are mode-neutral in a battle.
- The radar pair changes no simulation state. The hint lookups change what an AI or object script sees, never the simulation state itself: replays of battles whose scripts never ask for a hint object are unaffected.
