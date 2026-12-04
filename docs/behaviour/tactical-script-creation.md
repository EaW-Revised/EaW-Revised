# Tactical station-script queries and creation

Bounded read-only debug-build checks for the station-upgrade path. Evidence is
static consumer evidence; the retail timing witness remains open (legacy EAWR-3802).

| Rule | Behavior | Evidence |
|---|---|---|
| SSU-01 | Type `Get_Base_Level()` returns the authored unsigned `Base_Level` as a Lua number. It does not derive a level from the type name or clamp it to stock values. Extra arguments are ignored. | debug build: type query and field getter |
| SSU-02 | `Find_Player` takes exactly one string. Case-insensitive `local` reads the configured local-player slot, independently of the calling script or the selected player's human/AI flag. An empty roster or invalid local slot yields no player after the debug assertions. Ordinary skirmish setup first selects an entry marked local and not AI; without one it asserts and bypasses that normal lobby construction branch. Continuing after that assertion is not evidence for a supported retail AI-only skirmish. | debug build: binding, slot getter, player reset and skirmish player construction; WST-90..94 |
| SSU-03 | `Create_Generic_Object` takes exactly three arguments: type name or type wrapper, an extractable position, and a player wrapper. It creates through the active mode's ordinary object factory at that position with zero facing and the supplied owner, returning one object wrapper. Invalid arguments or failed creation raise a script error. It does not enter the tactical purchase queue or debit its price. | debug build: creation binding |
| SSU-04 | Type `Get_Tactical_Build_Cost()` returns the integer authored tactical price without player discounts. Multiplayer tactical uses `Tactical_Build_Cost_Multiplayer`. Campaign tactical uses `Tactical_Build_Cost_Campaign` when at least one credit, otherwise the multiplayer price. Extra arguments are ignored. | debug build: type query and mode-sensitive price getter |
| SSU-05 | Created-upgrade attachments retain full-width object wrappers independently of physical allocation, script instance and generation. Existing unsigned 64-bit save fields carry the wrapper unchanged. An object-script handle is a physical object ID below 2^37 or a direct-creation reference (bit 63 set); other values are refused on load and attach. A creation whose owner has no economy account (a defeated or account-less seat) raises a script error at the call instead of failing at the ordered commit, and a loaded direct-created upgrade must hold a physical object ID shared with no live unit or other held object. | project attachment seam |
| SSU-06 | `Spawn_Unit(type, position, player)` takes at least three arguments (extra trailing arguments are ignored): an object type handle (a name string is a script error), an extractable position and a player. It creates the unit, or every member of a squadron or company, at the nearest free spot to the position and returns the members as a list (a team container is not in the list). Invalid arguments raise a script error. The call goes through the ordered, replayed creation command, so the objects exist one tick after the call; the returned handles answer queries and take commands in the same script step. | walk of the original (synchronous creation in the object manager); argument count: debug build (at-least-three check) |
| SSU-07 | `Spawn_Special_Weapon(type, player)` takes exactly two arguments: a type name string and a player (no position). The object stands at the map's special-weapon source, the first source object in map data order (unverified with several sources) raised by the source's Layer_Z_Adjust, or at the origin without a source (not verified; our choice), and the call returns that one object. | walk of the original; ordering with several sources and fallback without a source not verified |
| SSU-08 | A staged creation answers for every object the commit will make: member k has the reference base + k, then each team container follows. Team membership uses the one grouping rule of the committed creation (`squadron_team_sizes`: contiguous teams of at most the authored maximum, in authored order), so a staged member's `Get_Parent_Object` names the team that will exist. Staged objects answer type, owner, position and parent from the staged values, appear in `Find_First_Object` and `Find_All_Objects_Of_Type` after the committed objects in creation order, and take the object commands of a committed object (Move_To, Teleport, Hide, Make_Invulnerable and the others); those commands queue after the creation in script order and bind at commit. | project command boundary (FH-40) |
| SSU-09 | Tactical `Find_Object_Type(name)` answers every game object type the loaded XML declares, not only the types the battle's forces, map and production reach: a mod's script-only stand-in type (declared in its game object files and named only by its Lua) is found and can be spawned. The remake materializes such types at load time: every declared game object type that a mounted script names as a string literal argument of `Find_Object_Type` is added to the battle's unit tables after the ordinary closure, in sorted name order, from the directories a space battle mounts (Library, GameObject, FreeStore, Miscellaneous and AI/SpaceMode of the effective layers; never Story or Interventions, which only the galactic story host runs). A GC-launched space battle answers the same names: the campaign's space-entry load scans once and loads the named types after its own closure, and each battle adds every named type its own forces, map and production do not reach after its closure, as a lookup-only type (a named type the battle cannot stage, because what it reaches is not loaded or fails a capability check, is left out of that battle only). Every battle binds its content strictly, so the campaign load keeps as lookups only the named types whose own closure binds as battle content; one that cannot is left out of every battle's lookups with a skipped-object load note instead of refusing the battles. Land loads and the galactic vocabulary and auto-resolve loads do not scan. These lookup-only types join no AI category team, attract pool, roster or build list. A script that picks the name at run time is covered through its own chunk: when a chunk calls `Find_Object_Type` or `Create_Generic_Object` with an argument that is not one string literal, or calls `Spawn_Unit` (which takes a type object, so the chunk found its type somewhere), its own whole short string literals are candidate names, and the declared game object types among them are loaded after the literal-named ones, as lookup-only types too (Thrawn's Revenge's MultiLayer keeps `ZLayer_*` dummy names in a table and calls `Find_Object_Type(heights[GameRandom(...)])`); a load note (`Data/Scripts` / `Find_Object_Type`) counts the types only candidates brought in. A name built by concatenation, or kept in another chunk than the lookup, is still not seen (project limit, counted by the load report); an unknown name still answers nil. | debug build: the type lookup searches the whole loaded type table; a mod diagnostic with a script-only dummy type |
| SSU-10 | `Create_Generic_Object(type name, position, player)` creates the named object (SSU-03) whatever the battle's forces, map and production reach, because the original resolves the name against every declared game object type. The remake loads these types the way SSU-09 loads lookup types: the scan also collects the first argument of `Create_Generic_Object` when it is a string literal (a name built at run time is counted, not guessed), so a mod's station doctrine script that creates its hidden upgrade object at match start (the `No_Doctrine_*` and `Default_Fleet_Status_*` objects of the Remake chain) finds the type in the battle's tables and its upgrade profile like any other table type. Such a type stays lookup-only for rosters, AI teams, the attract pool and victory rules. | debug build (SSU-03: the factory resolves the name against the whole type table; invalid arguments only raise); the scan scope is the project's SSU-09 limit |

The remake carries an explicit local view in its tactical script configuration.
Ordinary local starts select their human lobby seat. The headless AI-only
diagnostic explicitly selects its first configured lobby seat as the local view;
it remains AI controlled. This is a project fixture policy, not a claim that
retail's normal skirmish setup admits a lobby without a local non-AI entry.
Missing or invalid selections stay nil; scripts never substitute their owner.
The selected view participates in the native script-configuration identity.

RaW's station library queries local difficulty, then the station's base level,
then schedules direct creation of upgrade types. Those creations are distinct
from the ordinary research goal and its population-room gate (WAS-07/16).
Queue-completion bookkeeping (WPR-22) must not be inferred from a call to the
generic factory. Automatic effects of an existing upgrade object are WPR-51.

The current tactical factory capability is ordinary space upgrade objects with
loaded upgrade rules and a commandable owner. Other types, including station
level-up objects and upgrades requiring a station-backed bounty source, raise an
explicit Lua error. This capability boundary does not
claim support for ship, squadron or land factory creation. Direct objects persist
without a station holder and supply their ordinary existing-object bonuses.
They do not increment queued-build lifetime counts or tech, or remove an earlier
upgrade; those operations belong to WPR-22 queue completion.

FH-40 remains the project command boundary: world effects commit in order on the
next tick. The calling instance can immediately query its own returned reference's
validity, type, owner and position from its staged command. Other instances see
it after commit. The retained reference uses the high bit plus a 37-bit script
instance, a 20-bit command sequence and a 6-bit object index (one creation may bring up to 64 objects); overflow raises an error. This is a project
reference quota, not a retail object limit. The ordered world commit allocates
the ordinary hidden-object ID separately. Both identities and the position are
retained by replay/checkpoint state, independent of worker count.
If ordered factory execution fails after a staged wrapper was returned, the
entire tick fails before publication. Earlier creations in that tick, wallet
changes and the physical ID cursor remain uncommitted. Duplicate references,
unsupported factories and physical ID exhaustion exercise this contract on
1/2/4/8 workers, including a retry of the failed tick.

**SSU-05: created-object attachment seam.** A direct-created upgrade with an
authored `Lua_Script` uses the ordinary attachment lifecycle. Its script instance
and generation use the physical allocation ID; its `Object` wrapper keeps the
full 64-bit creation reference returned to the creator. Due pumps retain that
wrapper explicitly instead of deriving it from the script instance. The generic
script registry accepts nonzero 64-bit object handles independently of instance
identity; duplicate, instance and generation checks remain. Existing save fields
already store these handles as unsigned 64-bit values, so the save format is
unchanged. The production bridge contract checks attachment, wrapper identity,
continued object-turn effects and save/load on 1/2/4/8 workers.
