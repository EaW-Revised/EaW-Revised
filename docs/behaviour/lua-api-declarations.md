# Lua-visible Declaration Inventory Contract

The machine-readable schema-v1 index is [lua-declarations.json](../../plan/inventories/lua-declarations.json).

## Purpose

The inventory answers one bounded question: which literal Lua-visible names are declared by the selected registration sites in GlyphX reference revision `9541b8c183e540d05bbcf199921f6d71c33181e9`?

It is metadata, not runtime code and not a claim about behavior. It supports stub planning, missing-API diagnostics, coverage reports, and later per-API research. It does not authorize generating implementation bodies from the reference.

## Declared search scope

Paths are relative to `reference/GlyphX-Reference/Project1/Code`:

- `PGLua/*.cpp`
- `RTS/AI/LuaScript/*Wrapper.cpp`
- `RTS/AI/LuaScript/Commands/GlobalCommands.cpp`

The generated index contains 376 deterministic records. A record contains:

- `exposed_name`: exact visible spelling;
- `call_kind`: `global` or `method`;
- `receiver_type`: the declared receiver for a method, otherwise null. Receivers carry neutral names (`taskforce`, `story_event`, `wide_string`, ...); only one the game's own Lua scripts spell keeps its name (`GameObjectWrapper`, `GameObjectTypeWrapper`, `PlayerWrapper`). The FoC index uses the same names.

The committed index keeps only the visible Lua names, which are the mods' public API. The reference release's internal registration symbols and its file and line locations stay in the private extraction under ignored `out/research` (fresh public-repository release plan, audit A-4); a record that once carried them has neither key now.

The top-level object pins the schema version, reference name/revision/code root, declared glob scope, and limitations. Records sort case-insensitively by visible name and then by stable metadata fields.

This declaration index is schema version 1 and remains a metadata input. It is not the consumer/static Lua call inventory: that output is schema version 2 with text locations expressed as line/column and compiled PGLua locations expressed as persistence `prototype_id` plus zero-based `pc`. The [compiled-chunk contract](pglua-chunks.md) defines how those compiled locations are obtained without fabricating stripped source coordinates.

## Interpretation rules

| Rule | Behaviour |
|---|---|
| D-01 | A record means a literal binding was found in the declared scope at the pinned revision. |
| D-02 | The same visible name may have more than one record when it has different receivers, call kinds, or registration symbols. Consumers must not collapse those records into one behavioral API. |
| D-03 | No record means only “not found by this literal-name scan in this scope.” It does not prove the engine lacks the name; dynamic names, other registration areas, mode-gated setup, aliases, and native VM functions may exist. |
| D-04 | A registration does not establish signature, accepted value types, return count, side effects, determinism, game-mode availability, or failure behavior. Those require a separate reviewed behavior note. |
| D-05 | A consumer may use the inventory to emit “declared but not implemented,” “implemented,” or “outside indexed scope.” It must not label an inventory miss “unsupported by the original engine.” |

## Relation to FoC

The GlyphX index describes its reference revision, not FoC. The separate names-only [FoC registration index](../../plan/inventories/foc-lua-registrations.json) records 472 debug-build registrations: 145 globals and 327 receiver-specific members. The FoC debug build was compared with GlyphX in the [behaviour audit](debug-build-audit.md#lua-api-declarations) (debug-build behaviour audit):

- every global in the index is registered in FoC;
- the 22 wide-string methods (`append` through `substr` on the `wide_string` receiver) are not; FoC has no wide-string receiver;
- FoC registers 20 globals and 61 member names that the index lacks, among them the context globals `AITarget`, `Budget`, `FreeStore`, `Object`, `PlayerObject` and `Target`, the `GUI_*` functions, and every TaskForce method.

The FoC and Remake profiles of `tools/inventory/lua_inventory.py` use the FoC index for stub planning and missing-API reports; the base EaW profile continues to use GlyphX. A FoC index entry establishes a visible name on a receiver, not a signature or mode-independent implementation. A miss remains an index miss, not proof that an original engine lacks an API.

To regenerate the FoC index, run [FocLuaRegistrationDump.java](../../tools/ghidra/FocLuaRegistrationDump.java) in Ghidra against the FoC debug `StarWarsI.exe` with two script arguments: an ignored TSV output path and a names file under ignored `out/research/`. The names file gives the debug build's member and global registration functions and their namespaces as `member_function=`, `member_namespace=`, `global_function=` and `global_namespace=` lines, so the engine's names stay out of the committed script (runtime-only research symbol lookup); read them off the debug build's symbol tree. Headless: `analyzeHeadless <project dir> <project> -process StarWarsI.exe -noanalysis -scriptPath tools/ghidra -postScript FocLuaRegistrationDump.java out/research/foc-lua-registrations.tsv out/research/lua-registration-names.txt`. Then run `python tools/generate_foc_lua_index.py <TSV path> --receiver-names out/research/lua-receiver-names.tsv`; that ignored table maps each debug-build receiver to its neutral name, so the engine's class names stay out of the committed index. The extractor follows the registration calls and records literal visible names with receiver classes, including the two globals installed during Lua state setup (`LUA_PATH`, `Script`). The Python step checks the 20/61/22 visible-name differences against GlyphX before writing the names-only JSON. Keep the TSV and any decompiler output under ignored `out/research`.

`DECL-SCAN-01` is the private, reproducible literal-registration extraction performed against the pinned revision. The extractor and any inspection fragments remain under ignored `out/research`; only metadata is distributed.

## Calls the data makes that we do not serve

Sweep of 2026-12-24 on main 57a51bd06 over stock FoC, the Remake 4.0 chain, Thrawn's Revenge (TR), Awakening of the
Rebellion (AotR), Republic at War (RaW), Alliance at War (AaW) and Battlefront Commander (BFC). "Missing" means the host that
runs the script does not bind the name, so the call is a script error. "No effect" means the call is checked, noted
(`EAWR-SCRIPT-0216`) and ignored. Numbers are call sites in the scripts each data set runs, mod files over stock files. Found by
reading scripts and code; none of these effects has been reproduced in a run.

| Functions | Script host | Status | Stock | Remake | TR | AotR | RaW | AaW | BFC | Ticket |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---|
| `Spawn_From_Reinforcement_Pool` | battle story | missing | 10 | 10 | 10 | 14 | 10 | 10 | 10 | (legacy EAWR-11902) |
| `Is_Under_Effects_Of_Ability` | battle story, battle object, battle AI | served since the sweep (foc-tactical-ai FH-24a) | 6 | 6 | 6 | 8 | 6 | 6 | 9 | (legacy EAWR-11903) |
| `Enable_Behavior` | battle object, land story | served for 24 (`REVEAL`); 78 (`HOLSTER_WEAPON`) no effect | 3 | 3 | 3 | 5 | 3 | 3 | 3 | (legacy EAWR-11904, EAWR-11895); foc-tactical-ai TL-29. The 3 stock calls are in the land missions `story_empire_actiii_m09_land.lua` (78) and `story_underworld_actiii_m11_land.lua` (24) |
| `Cinematic_Zoom`, `Create_Cinematic_Transport`, `Play_Cinematic_Engine_Flyby`, `In_End_Cinematic`, `Do_End_Cinematic_Cleanup`, `Promote_To_Space_Cinematic_Layer`, `Start_Cinematic_Space_Retreat`, `Zoom_Camera`, `Rotate_Camera_By` | battle story | missing | 109 | 109 | 111 | 110 | 109 | 109 | 109 | (legacy EAWR-11907) |
| `Enable_As_Actor` | battle object, battle story | served since the sweep: a computer side's battle AI always stays; none is created for another player with an AI type, which is noted (foc-tactical-ai TL-27) | 3 | 14 | 4 | 28 | 3 | 3 | 3 | (legacy EAWR-11908) |
| `Add_Objective` | battle object, battle story | no effect | 1 | 1 | 1 | 13 | 1 | 1 | 1 | (legacy EAWR-11909) |
| `FogOfWar.Temporary_Reveal` | battle object, battle story | missing | 4 | 5 | 4 | 5 | 4 | 4 | 4 | (legacy EAWR-11910) |
| `Assemble_Fleet`, `Add_Force` | galactic AI plan | missing | - | - | 1 | 3 | - | - | - | (legacy EAWR-11911) |
| `Set_In_Limbo`, `Lock_Build_Pad_Contents`, `Disable_Orbital_Bombardment`, `Remove_Orbital_Bombardment`, `Disable_Bombing_Run`, `Force_Weather`, `Enable_Distance_Fog`, `Play_Lightning_Effect`, `Retreat`, `Enable_Dynamic_LOD`, `Is_In_Garrison` | land story, land object | missing | 57 | 58 | 77 | 72 | 62 | 57 | 57 | (legacy EAWR-11913); the counts include `Get_Hint`, bound since (BHR-11) |
| `Fire_Orbital_Bombardment`, `Bombing_Run`, `Release_Credits_For_Tactical`, `Sell`, `Set_Single_Ability_Autofire`, `Get_Bribe_Cost`, `Has_Garrison`, `Eject_Garrison`, `Can_Garrison_Fire`, `Are_On_Opposite_Sides_Of_Shield` | land AI plan | missing | 13 | 21 | 15 | 19 | 12 | 13 | 22 | (legacy EAWR-11914) |
| `Enable_Advisor_Hints` | galactic story | no effect | 4 | 4 | 4 | 4 | 55 | 4 | 4 | (legacy EAWR-11915) |
| `Should_Switch_Weapons` | battle AI | served since the sweep (foc-tactical-ai FH-25) | 1 | - | 1 | 1 | 1 | 1 | - | (legacy EAWR-11917) |
| `Give_Random_Sliceable_Tech` | battle | missing | 1 | 1 | 1 | 1 | 1 | 1 | 1 | (legacy EAWR-8641) |
| `EvaluateTypeList` | battle | partial | 1 | 1 | 1 | 1 | 1 | 1 | 1 | (legacy EAWR-8641) |
| `Set_Black_Market_Tutorial`, `Set_Sabotage_Tutorial` | galactic story | partial | 6 | 6 | 6 | 6 | 6 | 6 | 6 | (legacy EAWR-8134) |
| `Reinforce_Unit` | battle | partial | 5 | 5 | 11 | 6 | 5 | 5 | 11 | (legacy EAWR-8692) |
| `Camera_To_Follow` | battle | missing | - | - | - | - | - | - | 1 | (legacy EAWR-5350) |
| `Select_Object` | battle | partial | 60 | 60 | 60 | 60 | 58 | 60 | 65 | (legacy EAWR-9647) |
| `Check_Story_Flag` | battle | partial | 7 | 156 | 7 | 53 | 7 | 7 | 112 | (legacy EAWR-8016) |

Registered in the original, called by stock data, and not bound here, but not reachable: `Contains_Hero`,
`Contains_Object_Type` and `Destroy_Contained_Objects` belong to the fleet accident code of the human free store script,
which no AI player in the stock, TR or AotR data attaches.

## Original expected-outcome cases

### C-01: exact lookup

Given one metadata record named `Synthetic_Action` and a query with the identical spelling.
Expected: it reports the record and its location; it does not infer a signature. Covers D-01 and D-04.

### C-02: absent name

Given a query `Synthetic_Missing` with no record.
Expected: it reports “outside indexed scope” and names the pinned revision and scope. It does not claim the original engine lacks the name. Covers D-03 and D-05.

### C-03: same spelling on two receivers

Given two method records with the same visible name but distinct synthetic receiver types.
Expected: both receiver-specific records remain independently addressable. Covers D-02.

### C-04: repeatability

Given an unchanged pinned reference tree and extractor.
Expected: canonical JSON serialization and record count are identical. Covers D-01.
