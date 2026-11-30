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

## Remake behaviour

- `Find_Hint` and `Find_All_Objects_With_Hint` read `AiSetup::hint_objects`, a creation-ordered list of type, hint string
  and object identity. An entry answers only while its object is live in the world view. The bindings follow BHR-02 and
  BHR-03 exactly, including every error case.
- **Map hint objects.** The map stores a placement's hint string in an optional hint group beside the object record
  (docs/asset-formats.md, TED placements, with the decode evidence). Battle setup (`skirmish::ai_setup`, which the space
  skirmish, the land skirmish and the campaign battles all use) lists, in map record order, every placement that carries
  the `HINT` behaviour **or** a non-empty stored hint string, with its hint string (empty when none): stock scripts ask for
  story zones and placed units by hint (about three quarters of the literal stock `Find_Hint` call sites name a type without
  the `HINT` behaviour), so BHR-01's type gate alone would leave them answering nil. This widening is **unverified against the
  debug build** (fidelity list). An entry is one of two things:
  - a placement that became a simulation object at the start (a map object or placed force of the same record) is that
    object; it answers while it is live;
  - any other (a marker, a story zone) is a hidden **view row** of the script world: referenced inside `hint_object_namespace`
    (bit 62), at its placed position and yaw, owned by no player (id 0, the "none" value; seats start at 1), fully visible, kept
    out of the AI's unit selection, and reachable only by a lookup by reference (the two hint calls and every binding that takes
    the returned handle: position, distance, type, validity, owner). A row-only placement without a position has no object.
  A row is **not a simulation entity**: scans such as `Find_All_Objects_Of_Type` do not return it, and no unit, hash, checkpoint
  or content digest changes. Saves made before this change load unchanged.
- **Orders and markers.** An order that moves to, attack-moves to or guards a marker goes to its point (a marker is never an
  order's target object). Any order that names a marker as its unit or as its target object (`Despawn`, `Hide`, `Attack_Target`
  and the like) is refused when the script command is translated, with a command-unroutable diagnostic: the original acts on
  its marker object, here there is no simulation object to act on. In-turn ability uses skip a marker (it has no abilities).
- **Fidelity list.** (1) The original's markers are ordinary battle objects, so a type scan would also list them; here only
  the hint calls do. (2) Orders on a marker object itself are refused (above). (3) The owner of a marker is "no player"; the
  original's marker ownership by the placement's owner index is unverified. (4) Only the generic `Behavior` list is read for
  `HINT` (every stock and mod type declares it there). (5) A row-only placement without a position (the map loader skips those)
  has no hint object. (6) Script-spawned hint strings (`Spawn_Unit` hints) are still not recorded. (7) The widening to any
  non-empty stored string and the field-to-hint mapping (docs/asset-formats.md) wait for a debug-build check.
- `Add_Radar_Blip` and `Remove_Radar_Blip` check their arguments like BHR-04 and BHR-05 and, in a battle, stage one presentation request per call (OPC-11 in object-presentation-calls.md); the viewer keeps the blips outside the simulation state. Drawing them is a viewer follow-up. A galactic plan host records a diagnostic of kind unsupported-API per call, since it has no battle radar. Ground-only behaviour is not separated here: both calls are mode-neutral in a battle.
- The radar pair changes no simulation state. The hint lookups change what an AI or object script sees, never the simulation state itself: replays of battles whose scripts never ask for a hint object are unaffected.
