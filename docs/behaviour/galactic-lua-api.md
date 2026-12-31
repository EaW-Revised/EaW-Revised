# Galactic Lua inventory and host foundation

The [galactic architecture](../galactic-architecture.md#7-lua) uses the same
authoritative `ScriptScheduler` as tactical sessions. This foundation inventories
stock calls and supplies the mode boundary; it does not implement the galactic
AI evaluator, story graph, economy or movement adapters.

## Inventory evidence

`plan/inventories/galactic-lua-api.json` is reproducible metadata from the winning
FoC source hashes in the committed Lua manifest. The generator reads the
unpacked effective reference view and checks every selected script against its
pinned hash before analysis. No stock source bytes are emitted or committed.

The roots conservatively include galactic-mode AI plans, top-level AI
plans, galactic freestore scripts and all story and intervention scripts, then
follow literal `require` dependencies. Mixed-mode story and intervention roots
include tactical calls. These are an upper bound on the API surface, not proof
that every call runs in a galactic campaign. WGA-32, WGA-37..47 and WST-53..57
identify the galactic consumers and shared library contracts in the
[AI walk](walks/gc-ai.md) and [story walk](walks/gc-story.md).

Each resolved API has a status and source locations with call counts. Object
receiver expressions are retained as evidence but do not become distinct API
names. `bound` means shared scheduler infrastructure, `script` means a helper
defined in every applicable root's dependency closure, `partial` means a
standard-library call subject to sandbox policy or an adapter with narrower
host coverage than the conservative closure, and `missing` means a
registered engine API awaiting a galactic adapter (legacy EAWR-1991). Unregistered
callables and dynamic calls remain `unresolved`. `forbidden` identifies the
unsynchronized random capability prohibited by the authoritative sandbox; it
is not offered as a missing adapter. Tactical world bindings never
count as galactic bindings. Standard-library policy is specified in
[the Lua sandbox](../lua-sandbox.md).

The generated `galactic_api_inventory.hpp` contains only missing global API
names and members of engine global objects. `register_missing_galactic_api` installs named `EAWR-SCRIPT-0215` faults;
implemented names are explicitly excluded and registered by their adapters.
Missing object methods use `register_missing_galactic_method` with the adapter's
reserved handle kind. Faults stop and roll back the failing Lua transaction;
they cannot silently substitute tactical-world results.

## Runtime recovery coverage

The static inventory remains an upper bound. The following galactic adapters
have narrower, observable runtime coverage:

| API | Runtime behavior | Remaining gap |
|---|---|---|
| `Is_Corrupted` | AI game-object planet handles query committed corruption (WGA-451): plans and the freestore through the native owner, evaluators from the completed galaxy. Any other object is a script error. Unpublished corruption is unavailable, not false. | Other script hosts are not established by this AI binding. |
| `TaskForce.Is_Raid_Capable` / `TaskForce.Raid` | AI plans query retained fleet capability and issue ordinary goal movement with retained raid intent; native admission executes one hop toward the final target (GAR-01..02). | These are AI TaskForce methods, not general object or story-host bindings. |
| `WaitForStarbase` | AI plans retain a global block until the planet's current starbase level reaches the requested level, validated in the range 0..5 before truncation (GAR-03). | Other script hosts are not established by this AI binding. |
| `GlobalValue.Get` / `GlobalValue.Set` | Shared registry across AI and story: scalars, and tables as values-only copies (L-55). In every host, story scripts included, a script's `Get` answers its own `Set` of the same service before that write commits; other scripts see it after the commit. A write the registry quota refuses at the commit was therefore still visible to its writer until then. | Engine wrappers inside a table; when the original makes a write visible (L-55). |
| `Budget.Flush_Category` | A per-plan budget wrapper, installed after `Base_Definitions`, stages the owning player's native category flush. WGA-24 zeros available category cash without a credit grant; a registered category with no ledger account is a no-op, while unknown names remain script errors. | Other budget methods remain separate work. |
| `GiveDesireBonus` | Five typed arguments create a proposal-search block. Each `IsFinished` poll first tries the selected player's exact proposed goal type/target, adds to current raw desire with the ordinary 0..1e18 clamp, then returns true. With no matching proposal it checks the absolute synchronization-frame search deadline. Creation does not apply a bonus; `Result` is nil; repeated explicit polls can apply again. | WGA-497..503. Galactic retained plan callers are hosted; other mode owners remain unavailable. A successful request changes priority, not purchasing authority or a future timed modifier. |
| `Player.Enable_Advisor_Hints` | The story host takes a registered player, a mode name (`Galactic`, `Land` or `Space`, L-51) and a boolean, and returns no values. It publishes a presentation request for that player's HUD, which switches the enabled flag of that mode's hints alone; deadline and index stay (WGUI-104, GFC-28). Switching `Galactic` off stops the galaxy map's advisor hints (WGUI-71). Nothing enters the world, its hash or a save. | Only the galaxy map produces hints; the space and land flags feed the Droid Log checkbox (GREF-20) until battles show hints. A load in a new process starts with the flags on, where the original keeps them in the player's archive (GFC-41). What the original does with another mode name is not read: it is reported and changes nothing. |
| `Get_Story_Plot` | In AI plan scripts: returns a plot object for a loaded sub-plot of the campaign's story (name as written, case-sensitive), or a warning and nil. Plot: `Activate`, `Suspend`, `Reset`, `Get_Event(name)` (script error when absent). Event: `Set_Event_Parameter`, `Set_Reward_Parameter` (0-based index; index and number values are rounded to whole numbers, WST-56), `Set_Reward_Type`, `Set_Dialog`, `Add_Dialog_Text`, `Clear_Dialog_Text`, `Is_Valid`. Requests are ordered plain-data commands (`foc.story_plot`) committed by the AI engine to the plot engine in command order (WST-56, WST-26); edits are checkpointed in an optional tail of the campaign owner state (absent when nothing was edited). | Story-scheduler scripts (sub-plot Lua) still fault by name. Extra dialog text stays with the event and is shown by the story summary where the dialog's chapter says `EXTRA_TEXT` (WST-137).

Retail evidence for the budget flush is WGA-24; story plot semantics are WST-56. Plot `Suspend` ignores extra arguments.
Read-only debug-build inspection establishes that the desire API takes five
arguments and returns a timed bonus block, and that advisor-hint control changes
a per-player presentation toggle and returns no values. Neither the stub nor a
retired plan proves why a simulation frame is slow: retirement prevents that
plan's authored execution, while a timing claim requires a phase measurement.
GC-only infrastructure member extensions retain the protected built-in call
and existing members, so a missing member of an infrastructure object can fault by
name. Existing infrastructure calls/members and tactical namespace protection
cannot be replaced by these extensions.

## Mode guards confirmed against the wiki

The Focumentation cross-check (legacy EAWR-2170) read the registered guards of several calls
the wiki labels galactic-only. `Find_Path` raises a script error outside galactic
mode and from a non-AI viewpoint (planet-list result). The object method
`Get_Planet_Location` is valid only on galactic-mode objects. `Release_Credits_For_Tactical`
is valid only in a land tactical battle, for an AI player with a galactic AI (WGA-54).
`Apply_Markup` (WGA-429) and `Purge_Goals` need an AI player with the matching
perception or planning system. No mode guard was found for `FindPlanet`,
`Get_All_Planets` or `Is_Corrupted`, so the wiki's "GC only" label for those three is
unconfirmed by static reading, and a runtime check is wanted. Evidence: debug build F2170-E07.

## Host boundary and scheduling

`ScriptedGalacticSession` owns a `GalacticSession` and distinct AI and story
scheduler sets. Fresh GC schedulers use a galactic clock profile at one frame
per 1/30 second; instance IDs are unique across both sets so their shared
counter-based random keys cannot alias. The whole-game coordinator remains
responsible for gating the parent when a tactical child is active.

At each recorded session tick the bridge admits player input, translates the
previous service's ordered script commands into typed `GameCommand` input,
steps the galaxy, services AI when the galaxy ran and services attached story
scripts at that barrier. The translator must supply an AI or script seat;
scripts cannot impersonate a human seat. Accepted input and both script hosts
share each system seat's sequence cursor. Unsupported verbs and invalid orders
are reported deterministically and never reach world storage.

`GetCurrentTime` and `.Frame` read the completed galactic frame. AI service ticks
advance only unpaused. Story service ticks advance at recorded session barriers
while mode time stays frozen during pause (ADR-013, WST-12). WST-54 throttles
thread pumps only when both `ServiceRate` and `LastService` are numbers and
elapsed time is at most the rate; it stamps `LastService` after pumping and
detaches a finished attached script. Attached suspended plots still receive Lua
service (WST-16); graph activity is the future story reducer's responsibility.
Adapters prepare typed notifications from the stepped world and consume ordered
reports through `GalacticScriptEngine`, without changing the galaxy directly.
They key events from the supplied scheduler's next service tick, use their own
reserved producers, and leave story thread pumps and stamps to the bridge.
Decisions must derive from supplied world and scheduler state; a future adapter
with additional mutable state needs its own checkpoint and hash contribution.
Pure preparation may use the executor; Lua service uses the existing
`script-instances` partitioned phase and ordered commit.

Stock `Sleep` and `Register_Timer` are Lua helpers using mode `GetCurrentTime`.
The lower-level C++ `BindingContext::start_timer` retains scheduler-service-tick
deadlines; it is not exposed as a galactic elapsed-time API by this foundation.
Future adapters must use the stock mode-time helpers or provide explicit
galactic-frame timer semantics.

## Checked API behaviour (Focumentation cross-check, debug build)

Rules for the adapters of the missing names above; the wiki page "Lua Commands" and
"Lua and XML: EvaluatePerception" were compared and the debug build decides.

- **GA-01 `FindTarget.Reachable_Target` answers an AI target, never a game object.** For an
  object target (a planet, a unit) the answer is an AI target wrapping it, and a caller converts it
  with `Get_Game_Object()`; stock `galacticfreestore.lua` does so for every planet it picks, and the
  story and intervention scripts do the same. A region answers its AI target as well. No candidate
  gives nil. Contrast `FindTarget` with a TaskForce, which answers the game object for an
  object target (FT-01). The wiki is right; our binding (`find_target` in
  `src/script/foc/plan_bindings.cpp`) answers the game object for both forms, so
  `Get_Game_Object()` on the answer would fault as a missing API (L-16) and the freestore's planet
  redistribution (WGA-34, WGA-35) could not run. Two stock callers use the answer directly: the
  tactical freestore tests it with `TestValid` and passes it to `Fire_Special_Weapon` (M2), and the
  force assembly passes it on as a staging target, so AI-target handles must be accepted there.
  The galactic story scripts' form is WST-133.
- **GA-02 `Find_Path(player, from, to)`.** Exactly three arguments. Only in the galactic mode (any
  other mode is a script error), only for a player with an AI (otherwise an error). `from` and
  `to` are each a planet game object or an AI target wrapping one. The answer is a sequence of
  planet game objects, one per hop of the AI path finder; a bad argument gives an error and no value.
- **GA-03 `GetCurrentTime.Galactic_Time()`** answers the galactic mode's frame count times the
  logical frame length in seconds. It faults when there is no galactic mode (a skirmish).
- **GA-04 `Is_Campaign_Game()` and `Get_Game_Mode()`:** see L-51 in `lua-script-model.md`; the
  campaign test is also true inside a tactical battle that has a galactic parent.
- **GA-06 Object calls with a galactic precondition.** `Get_Planet_Location` is valid only on an
  object owned by the galactic mode (any other mode is a script error); it walks up the object's
  containers to the first one that is a planet and answers it, or nothing when none is. A story script gets this
  answer for an object it spawned or assembled earlier in the same step too: the original creates the object at once, the
  remake asks the story batch for an object the completed world does not hold yet.
  `Is_Corrupted` answers whether the planet is corrupted. `Force_Test_Space_Conflict` works only
  for fleets and planets (a script error otherwise). `Set_Check_Contested_Space(flag)` takes
  exactly one boolean; a galactic story script binds it, and the flag holds from that call in the
  step's order, so it covers an `Activate_Ability` made between a false and a true (WGCH-160). `Mark_Parent_Mode_Object_For_Death` marks
  the object's counterpart in the mode its battle came from; a galactic object has none, so in a campaign it does nothing and
  answers nothing, and on a dead object it is a warning (debug build, read 2026-12-24). The
  wiki's remaining GC-only notes (`FindPlanet`, `Get_All_Planets`, `Release_Credits_For_Tactical`, the
  effect of `Invade` outside the campaign) were not read.
  `Get_Type` wraps the object's original type in every galactic script (WGA-312). A landed or orbiting ground company is
  shown as its transport, and the script still gets the company, so `Is_Hero` and a free store's table of hero names work.
- **GA-07 `Resume_Hyperspace_In()`** takes no argument and releases the held hyperspace-arrival
  cinematic only while a space battle is the active mode (WST-50); in any other mode it does
  nothing. It is the release for a link to a battle whose pre-battle cinematic option is 2 (WST-50).
- **GA-05 Script throttle:** story sub-plot scripts use the same `ServiceRate`/`LastService` gate as
  every other engine-serviced script (L-29), already stated for story as WST-54.

## Story host world reads (scripted starting forces)

A story script that walks the galaxy (Remake's Web Way starting forces and neutral reinforcements; stock
`story_campaign_underworld.lua` also lists every planet and asks a perception equation) needs these reads. They
read the completed world through the story's snapshot reader and immutable campaign facts, as `Find_First_Object`
does; nothing is staged, so a campaign whose scripts only read keeps the partitioned story service. Evidence:
**data** = what the mounted scripts require (they compare, filter or do arithmetic on the answer); **assumed** = no
capture or debug-build walk yet (fidelity list); a debug-build walk would settle each assumed row.

- **GA-08 `FindPlanet.Get_All_Planets()`** answers a list of every planet of the galaxy, destroyed planets included
  (scripts filter them with `Is_Planet_Destroyed`), **newest first**: the original keeps the planets in their own list,
  puts each new one at its head and answers it from the head, and a campaign creates its planets in the order it names
  them, so the planet named last is element 1. Identities are given in that order, so ours lists descending identity.
  Inclusion: data. Order: debug build (planet query, list insertion and walk, 12-11).
- **GA-09 `Get_Owner()` on a planet** answers its owner player; on any other live object its owner; on a dead or
  unknown object nothing. Data (scripts read the owner's faction); the planet case is assumed to be the political owner.
- **GA-10 `Player.Get_Faction_Name()`** answers the faction identifier in upper case: the stock and mod scripts compare
  it against `"EMPIRE"`, `"REBEL"`, `"PIRATES"` (data; RGC-126 keeps it separate from the display name).
  The galactic AI's plan, free-store and evaluator scripts read the same, and their `Find_Player(<faction>)` takes the
  authored name in any case.
  `Player.Is_Neutral()` answers the faction's authored `Is_Neutral` flag (assumed). An unregistered player is a script error.
- **RGC-126 `Player.Get_Name()`** answers the stored display name for both human and AI players. Default campaign players
  take the localized text named by their faction's `Text_ID`; human network players take their supplied player name.
  The campaign setup agrees and persists the resulting names so scripts read the same values after a restore. The current
  galactic front end selects the English text database. In a networked campaign ONLY the host resolves a default name, once,
  before preparation: the list travels in the host's preparation manifest (so it is covered by the manifest identity and the
  prepared-inputs digest), and a restored checkpoint with no stored names takes the host's resolution in the transferred
  roster. No guest reads its own text database, so two peers with different text databases still see the same `Get_Name`
  values, the same state hash and the same saved bytes. For shared seats, the lowest seat supplies the faction player's name.
  A bad argument (an extra one) is a nonfatal warning and answers nothing, the thread runs on: the class RS-01 walked on `Find_Player`,
  not walked on `Get_Name` itself (we are never stricter than retail's log-and-nil).
  Evidence: debug-build player and faction startup paths; shared-seat selection is our co-op policy.
- **GA-11 `Is_Planet_Destroyed()`** answers the control owner's ruin state of the planet (assumed); an object that is
  not a planet of the galaxy is a script error.
- **GA-12 `Type.Get_Combat_Rating()`** answers the type's combat power metric (the same value the galactic
  AI's force estimate reads, WGA-182). A type without the metric is a script error.
- **GA-13 `EvaluatePerception(name, player[, object])` from a story script** follows GOL-17 (target planet or the
  object's planet, completed world, no fog, unanswered lookup = script error of the thread). A wrong argument (not two or
  three, a name that is no string, a second argument that is no player, a third that is neither an object nor a target) and
  a name no equation defines are script errors of the original (WGA-422): the call answers nothing, the thread runs on to
  its yield, then the whole script ends (L-61). A lookup only this host cannot answer still ends just the asking thread, since
  the original answers it. Besides the GOL-17
  lookups it answers `Variable_Target.Hints.<name>` from the player's authored galactic markup, as the AI does (WGA-428;
  Thrawn's Revenge's plot thread asks `Priority_Target` before it switches the AI players on),
  `Variable_Target.IsSurfaceAccessible` (the planet's production surface access, the value the
  AI reads) and `Variable_Target.BaseIncome` (the campaign's normalized authored planet income, the value the AI
  reads, supplied as a campaign fact). Any further lookup goes to the AI's perception code as GOL-17 says, for example
  `Variable_Self.StructureCount` (WGA-286/514) or `Variable_Target.TimeSinceSpaceConflict` and `TimeSinceConversion`, which
  Awakening of the Rebellion's missions ask about every planet to see whether the player just fought there. The equations load only when a mounted story or library module names
  `EvaluatePerception` or `Reachable_Target`. Data (the Web Way start asks `Is_Planet_Surface_Accessible`, `Is_Planet_Wealthy`,
  `Is_Planet_Very_Wealthy`).
- **GA-14 `Type.Get_Max_Range()` and `Type.Get_Min_Range()`** answer the type's authored targeting reach (the values of
  `Targeting_Max_Attack_Distance` and `Targeting_Min_Attack_Distance`, 0 when the type has none), in a story script and in an
  object script alike; neither checks a parameter (debug build, read 2026-12-09: both answer one number for any type wrapper). Object
  scripts of several mods read the reach before they test the mode, so a missing method ended them in a galactic game. A catalog type
  nothing places answers its authored values too, read along its variant chain.
- **GA-15 `Is_Valid()` on a game object** answers true while the object exists: a planet of the galaxy (destroyed planets
  too) or an actor that is neither dead nor being deleted; otherwise false. The stock `TestValid` asks it, so without it every
  object a story script held tested invalid: the Underworld campaign's mission 7 waits until `TestValid` finds Tyber Zann and
  Urai Fen at Bespin, and never started by itself. Debug build: the wrapper answers whether it still holds its object, which
  the game clears when the object is deleted. It reads the completed world, and asks the story
  batch for an object that world does not hold yet, so an object the script created earlier in the same step is valid at once, as
  in the original, which creates it at the call. Data: the Underworld campaign's `Roaming_Empire_Space_Force` spawns its fleet and
  tests it in the same step. An object the script removed earlier in the same step, or one held by a removed company, is invalid at once, as in the original: `Despawn` marks the object for deletion and its script wrapper drops it at the call (debug build). A mod's planet transfer despawns a company once for all its members with this test (a stale answer spawned the company once per member).
  A player wrapper answers true while it names a player of the campaign (GOL-15); without it `TestValid` refused every owner and
  killer, and Thrawn's Revenge's scoring handlers passed an empty faction name on.
- **GA-16 `Get_Parent_Object()`** answers the object holding a live actor: the transport a passenger rides in, the fleet a ship
  or transport is in; an actor nothing holds (a fleet, a landed unit) answers its planet. A planet, and a dead or unknown
  object, answer nothing. Debug build: the wrapper answers the object's parent, or nothing. Data: mission 7 assembles the
  Underworld units at Bespin whose parent is a fleet.

- **GA-17 `Player.Is_Ally(other)`, `Player.Is_Enemy(other)`, `Player.Make_Ally(other)`, `Player.Make_Enemy(other)`** (legacy EAWR-6819).
  A player holds one stance toward every other player: ally, enemy or neutral. `Is_Ally` and `Is_Enemy` answer whether it
  is ally or enemy, so both are false for a neutral pair; a bad argument is a script error and answers false. `Make_Ally`
  and `Make_Enemy` write the calling player's stance only (stock scripts call both directions). Every galactic rule reads
  that table, so the change reaches the galactic AI, which arriving fleet raises a space battle, a battle entered
  afterwards and the victory tests. The call itself raises no battle for fleets already in one orbit. Ours: the stance is
  the relationship table and the creation rules' enemy flag, written through the command journal; a `Make_*` call with a
  bad argument is a script error, as in a story battle (TL-24). Deviation: the story engine's friendly and enemy event
  filters keep the campaign's starting relationships. Debug build (player wrapper and the player's stance table).
- **GA-18 Stances after a tactical battle.** When the galaxy resumes after a tactical battle, the original establishes the
  default relationships again: itself and the same faction are allies, a pair with a neutral faction is neutral, and the
  faction data's allies and enemies apply. A pair the data names in neither list keeps what a script set. Debug build
  (galactic mode resume). An auto-resolved battle or a retreat at the pre-battle prompt is no mode switch and keeps the
  stances.
- **GA-19 Type and object questions of mod story scripts.** `Type.Get_Build_Cost()` answers the type's authored credit cost
  without a producer (RGC-125; also in the campaign AI's scripts), 0 for a type that authors none (WGEP-92), and `Type.Is_Hero()` the hero rule of the type it builds (WTA-36: first company unit, else
  first squadron unit, else the type itself; named hero or special weapon in space). Every company class counts, a `GroundCompany` variant with
  its own member list too; the wrapper's own flag does not. The campaign AI's scripts get the same
  hero answer: a free store script that asks it can send every hero on at each unit service, outside the share for other units. `Has_Property(names)` on a game object
  is true when any named property bit overlaps the current type's properties, and an unknown name is an error (EX-56).
  `Get_Game_Scoring_Type()` on a galactic object, in story and object scripts, answers its original type. This is inferred
  from WGP-117: that row also names team-company and transport dummy-company cases, which were not walked.
  `Script.Debug_Should_Issue_Event_Alert()`, which the base library's event pump asks, answers false (no debugger).
  `Is_Hero` needs the unit data of the type: for a type nothing places it is a named script error, not a guessed answer.
  `Type.Get_Score_Cost_Credits()` answers the authored `Score_Cost_Credits`, 0 without one (WBF-45), and a placed type that
  authors no build cost costs 0. `Get_Final_Blow_Player()` on a galactic object answers the player with the final blow, the
  neutral player without one (debug build, read 2026-12-24). Only the object of a running scoring call has one (WGP-104): the
  galaxy does not keep it afterwards.
- **GA-20 `Type.Get_Tech_Level()`** answers the type's `Tech_Level` as a number, in a story script and in an object script
  alike; it checks no parameter, and a type without the tag answers 0 (debug build, read 2026-12-16: the type wrapper
  registers the method and returns the type's tech level). AotR's tech library compares it with the player's
  `Get_Tech_Level()`. The original has one type wrapper for every mode, so a space battle's scripts and the AI's scripts
  get the same answer, for any type a script can hold: a projectile (`Get_All_Projectile_Types`) or a map prop answers its
  own `Tech_Level`, 0 without one. Where two names share a type ID (AG-12), a battle answers for the object it selected:
  the unit its tables keep, else the first definition in load order, which a map placement takes too. In ours only a type with no level (its variant chain is a cycle) is a named script error.
- **GA-23 `Planet.Get_Next_Starbase_Type()`** answers, as an object type, the star base the planet can build next, or
  nothing. Without a star base it is the first base of the owner's faction, which the original names for the Rebel and
  Empire factions only (`Rebel_Star_Base_1`, `Empire_Star_Base_1`); with one it is that type's `Next_Level_Base`. The type
  answers only when its `Base_Level` is at most the planet's next level: 0 while a star base is being built or above the
  planet's maximum star base level (at most 5), 1 without a star base, otherwise the current level plus one. A receiver
  that is not a planet is a script error. Debug build, read 2026-12-16.
- **GA-28 evaluator scripts from a script's perception.** A story script's `Script_<module>.Evaluate` lookup runs the
  mounted evaluator script (GOL-22).
- **GA-24 `Variable_Self.BudgetAllocation` in a script** reads the share the AI budget gives that goal category at the time
  of the call (WGA-512); a player or category without a budget reads zero. Ours plans the AI beside the world, so a script
  reads the budget the AI last published to the world, the one bills are decided against, never the one being planned. Without the galactic AI's budgets the lookup is
  unavailable. `GameRandom.Get_Float` in a story script draws from the game stream in the forms of L-54.
- **GA-25 Planet `Change_Owner(player)` in a galactic story script.** Exactly one argument, checked first. On a planet it is
  the planet-faction change of the `PLANET_FACTION` reward (WST-42), done at the call: the same owner does nothing; otherwise
  the ground special structures go, a human old owner's forces leave (another's are destroyed, below), the political-control modifiers go and the new owner gets
  the planet. What the script creates there afterwards stands, and `Get_Owner()` answers the new owner at once; other reads
  see it from the next step. Ours: the forces the change removes (below) are gone for the script at the call, before what it creates next: a human old owner's leave, and for any other old owner every destroyed one reads as gone. Debug build: the object wrapper takes a planet to the same faction-change routine as that
  reward, and any other object to an object owner change, which ours does not host in story scripts (a script error).
  When the old owner is not the local player, every orbiting fleet and landed transport not of the new faction is destroyed,
  third parties included, and their named heroes are scheduled to respawn (debug build). Ours does the same, taking a human
  seat's player as the local one, so every peer agrees.
- **GA-26 `Get_Distance(x)` on a galactic object** takes exactly one argument, an object, planet or AI target, and answers
  the single-precision length between the two galactic positions. A fleet is where it is; any other unit is at its planet.
  A dead object answers nothing. An argument without a position is reported and then measured from the origin, as the
  original does (debug build).
- **GA-27 Station questions.** Planet `Get_Starbase_Level()` answers the station level (0 without one); on anything but a
  planet it reports and answers nothing. It reads the planet's base record at the moment of the call, so it answers the new
  level directly after a `Spawn_Unit` of a star base in the same script step (debug build). Type `Get_Base_Level()` is SSU-01. `Find_Path` is GA-02 and answers for any player the campaign's `AI_Player_Control` gives an AI player type, the human
  included (WGA-02, WGS-136; TR's custom campaigns call it for the human faction). `FindTarget.Reachable_Target` asks for the same AI player and so answers for that human too (WST-133, WGS-136). Ours builds the AI's route
  table from the completed world, as `FindTarget` does, where the original reads its periodically refreshed table
  (WGA-137..139). The table is built once per player and completed world, so a call costs a script one row of it: Halo's morale
  script asks for the path between every two of its planets in one step (about 5,400 calls).
- **`Create_Thread(function)`.** The original takes a function name only: any other value is a script error and no thread
  starts (debug build, thread creation). Ours refuses it too (L-20, L-26).

## State, replay and remaining adapters

The GC clock save identity is separate from tactical saves; default tactical
save bytes and clock validation stay unchanged. The existing scheduler
persistence stores the frozen mode clock alongside its service tick. The bridge
hash includes named AI/story scheduler hashes, pending script commands and seat
routing cursors. Off-thread world hashing derives the same combined digest.
The world's replay records translated commands and reproduces the galaxy without
running scripts; full Lua replay also requires the pinned modules and adapters.

The foundation exposes each host's scheduler save blob and a typed
`GalacticScriptSave` barrier package carrying those blobs, pending orders and
routing cursors. `restore` takes a galaxy restored to the same barrier and
schedulers with matching pinned modules, bindings and config; the caller then
registers the same pure adapters. Full checkpoint section encoding and adapter
state belongs to checkpoint wiring; the script package alone is not a
whole-game checkpoint. World queries, shared
session flags, story graph/rewards, lifecycle attachment and AI plan service
remain explicit inventory gaps. This does not claim stock solo GC or story
campaign acceptance.

Synthetic tests cover typed next-tick routing and world replay, paused clocks,
strict story throttling, missing-API diagnostics, terminal host failures,
GC scheduler save/load, script-barrier restore-and-continue and 1/2/4/8 worker
combined-hash equality. Inventory tests
check pinned bytes, helper scope, dynamic calls and ambiguous dependencies
without requiring installed game data.

The story host binds `FindPlanet(name)` to the current campaign planet identities. An absent name returns no values; additional arguments are ignored. A missing or non-string first argument reports an error and ends the script. The host uses ASCII case-insensitive matching (unverified) and chooses the newest planet (highest identity) for duplicate names, as the original takes the first match of its newest-first object list (RGC-113). The story host also binds `Find_First_Object(name)` to a live object of the named type or a named planet. The lookup reads the current completed publication, filters dead and pending-deletion actors, matches their current representation type and chooses the newest match (highest identity, RGC-113). As in the original, where a script call acts at once (SSU-06), a story step finds the object its own earlier `Spawn_Unit` created and no longer one it despawned; a mod's popup spawns a unit and looks it up in the same step (legacy EAWR-8793). A type wrapper answers `Is_Valid()` true while it names a type, as in the original (debug build); the stock `SpawnList` tests each type with it and spawns nothing without it. It returns nil when no match exists and interns the ordinary game-object handle when one exists. Mounted type names supply the lookup registry; there is no fixed list of heroes or mod objects. This is a conservative implementation from the story corpus call sites (WST-57): case folding, invalid-argument handling and the treatment of transformed/company objects remain unverified gaps. A query scans the published actor list only when Lua asks, with no added per-tick entity pass.

The galactic object-script host binds `FindPlanet(name)` and `GameRandom` / `GameRandom.Free_Random` with the story host's rules (RGC-113, RGC-195..198), and `Player.Lock_Tech` / `Unlock_Tech`, applied in the ordered commit of its script report like the story calls. Both only move the type between the player's build-locked and unlocked lists (debug build, player wrapper): no story reward, no tech level change. A bad or nil type is reported and ends the script while the calling thread runs on (WST-126a); both calls apply in a campaign with no story plot (WST-126b).

The galactic AI host (plan, freestore and evaluator scripts) binds the same three lookups the story host has, with the story host's choices (the evaluators also have `FindPlanet.Get_All_Planets`, GA-08): `FindPlanet(name)` answers the planet of that authored name (ASCII case-insensitive, the newest planet for a repeated name, nil for an unknown name) and a missing or non-string name is a script error; `DiscreteDistribution.Create()` is the one list definition of RGC-190..194, drawing from the AI player's own random stream; `Get_Story_Plot(name)` reaches the campaign's loaded plots (WST-56). The plan-definition loader does not host `DiscreteDistribution` or `FindPlanet`: a definition load runs no weighted draw and no planet lookup.

The galactic AI's plans and freestore scripts bind `Spawn_Unit(type, planet, player)` with the story host's rules (RGC-176..178, GOL-08, RGC-91): a bad argument is reported and ends the script, success answers a table with the creation's first object, and the story hears of what was constructed. The creation is one of the AI player's decisions, like a magic plan's force: the script has the object at once, and the world takes it with the AI's other decisions of that turn, under the same identity. `Despawn()` on an object of the galaxy leaves with the same decisions, after the turn's creations (a script that despawns a unit and spawns its replacement therefore has both take effect on one tick, creation first); until then the script's reads still answer the object, where the original drops it at the call. `Despawn()` on an object made in the same turn does nothing yet.

The galactic AI's plans and freestore scripts bind `Assemble_Fleet(units)` with the story host's rule (WST-98); one implementation serves both hosts. The merges and lifts are decisions of the AI player, like `Spawn_Unit`: the script has the resulting fleet at once, its later calls of the turn see the fleets as assembled, and the world takes the orders with the AI's other decisions of that turn, journals each once and gives a new fleet the identity the script already holds. A script error leaves no order behind. A TaskForce whose fleet was merged into another one goes on with that fleet, so its next move, raid or invasion takes everyone aboard. One limit, shared with the AI's other decisions: when the world refuses a merge at the moment it applies, because something changed after the script's turn, the script has already been answered.

`TaskForce.Add_Force(object)` appends that one object to the TaskForce's list and does nothing else to it (legacy EAWR-11911). It returns nothing.

- The next line of the script finds the object: `Get_Unit_Table`, `Get_Force_Count` and the TaskForce's orders see it at once.
- A fleet stays one entry and is not split; a planet is accepted like any other object; the same object added twice is listed twice.
- A unit that another plan holds is shared: both lists hold it, and the other TaskForce keeps the unit and its reservation. The free store does not change: a free unit stays free, a reserved one stays reserved for its plan.
- Nothing is merged in the galaxy; `Form_Units` is the call that merges.
- A nil, a type, a number, a TaskForce, an AI target, a dead object or a missing argument is a script error. It ends the whole plan script; the lines up to the next yield still run.
- A TaskForce without a fleet takes the fleet that an added unit is in. A fleet object gives it none: `Move_To` and `Form_Units` on such a list are then script errors.
- `Are_All_Units_On_Free_Store` does not look at the list (SAE-04).
- Added objects do not count as units that the plan asked for. When none of those is present or still to come, every loss or release of an added object signals `No_Units_Remaining`, also while others are listed. In the original, losing or releasing an added object also takes out one planned entry of the same type; ours never counts added objects. No known plan does this.
- A release takes the object out of this list and clears only this plan's own reservation. A unit that is not in the free store goes back into it (WGA-163), even while another TaskForce lists it. A fleet at a planet never enters the free store.
- A listed fleet that is destroyed or merged away leaves the list without an event.

Project choices: `Release_Unit` on an object that is listed twice takes both entries out, and its loss signals `Unit_Destroyed` once. The list is saved as it is; a saved TaskForce marks the added entries in the attack-target column, which galactic plans do not use otherwise. A battle plan does not serve the call.

A story script's `Activate_Ability()` or `Activate_Ability(type)` on a fleet or one of its ships follows WGCH-223 (gc-corruption-heroes.md): the units deploy to the planet they orbit.

**Object list order (RGC-113).** Every galactic script query that lists objects, or answers the first of several, answers the newest first: `Find_All_Objects_Of_Type` (story, object and AI scripts), `Find_First_Object` (story, object and AI freestore), `FindPlanet` (story and AI) and `FindPlanet.Get_All_Planets` (story, AI, AI evaluators, and a campaign battle's scripts). The key is the object identity, descending: identities are given in creation order, never reused and saved with the world, so every peer and a loaded save answer alike. One exception to "identity order is creation order": what the galactic AI creates in an asynchronous window takes identities reserved at the window's start, so it sorts as created then, not at the later frame its effects apply.

Story player handles expose `Get_Difficulty()` per WTA-47. The current campaign AI selection supplies each AI player's level; other registered players answer `Normal`. Standard levels are returned as `Easy`, `Normal`, or `Hard`, including when setup stores uppercase keys. Rebuilt schedulers bind the same setup and include difficulty and the type-name registry in their content identity, so saved player handles retain their meaning.

The plan catalog's own pacing query loads the mounted `PGTaskForce` library if the plan has not already provided `DifficultyBasedMinPause`. Existing plan-specific functions remain authoritative and library dependencies resolve through the mounted manifest. No native pause table is substituted. This repairs host-generated faults in unrelated intervention definitions (WGA-25/38/42); the precise retail initialization order remains an open gap. `_CustomScriptMessage` is a harmless debug sink in plan-definition VMs, as in the story host. Missing or faulty libraries still produce per-plan load diagnostics and do not abort the campaign.
