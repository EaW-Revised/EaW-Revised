# Authoritative Lua sandbox and scheduler

Contract for the Lua sandbox (legacy EAWR-247),
2026-09-26: the sandbox, canonical iteration, script time and randomness, and the tick
scheduler of the authoritative Lua profile. It implements the
[multiplayer readiness](multiplayer-readiness.md) policy with the amendments listed there,
on the soft-float VM of the [numeric profile](lua-numeric-profile.md). The
[P0 host](lua-runtime.md) is unchanged. Policy identity `eawr-lua-sandbox-v5` (v2 meters the
table library and `string.rep`; v3 adds metered pattern matching and the memory quota; v4 accepts
`gcinfo`, `print` and `loadstring` as described under the library surface; v5 counts a script by its program), random
stream identity `eawr-script-rng-v1`; changing a rule below needs a new identity, and both
belong to session identity, to saved state and to state hashes ([persistence](lua-persistence.md)).
v2 (2026-09-27) charges the table library's size-driven loops and `string.rep` to the budget
(Costs, below);
a v1 save or session is rejected. v3 (2026-09-27) charges pattern matching steps and adds the
memory quota (Costs, Memory quota); a v2 save or session is rejected. v4 (2026-11-12)
turns `gcinfo` into a constant, `print` into a log line and `loadstring` into a metered text
compiler, and removes the `newproxy` stub; a v3 save or session is rejected, and a v3 peer is
refused at the lobby (rules domain) and at a skirmish match (sandbox domain) (legacy EAWR-6803). Every v4
state hash also differs from v3 without any script behaving differently: the saved bytes hold the policy
identity, the manifest digest, each instance's logical-memory baseline (the new globals count toward it), the
protected-name list and the saved globals (`print`, `gcinfo` and `loadstring` are plain C functions now,
`newproxy` is gone), so golden hashes of scripts that call none of those names move once, identically on
every v4 peer. v5 (2026-12-12) counts a script by the program it compiles to (CS-05, CS-06): no digest covers its
text, and the memory account leaves out debug records and the compiler's own working memory. Every state hash of a session with
scripts moves once. The scripts behave as before, except that one near the memory quota reaches it later. A v4 save or
session is rejected.

Code: `src/script/sflua/sflua_sandbox.*` (inside the VM) and
`include/eawr/script/authoritative/` with `src/script/authoritative/` (scheduler). The
upstream Lua 5.0.2 `.c` sources stay unmodified; some of their compile wrappers (in
`src/script/sflua/upstream/`) changed. `upstream/ltable.cpp` renames upstream `luaH_set` and `luaH_setnum` while including
`ltable.c` and defines the public names as a sandbox check (protected bindings, read-only
tables, weak and finalizer keys, identity assignment, sort comparator writes) followed by
the upstream call; `ltable.c`'s own calls (rehash) keep the upstream functions.
`upstream/lapi.cpp` does the same for `lua_newthread`, so a new coroutine is charged to
the memory quota and inherits the creating state's hook. The same renaming puts the memory
charge in front of `luaH_new` (`ltable.cpp`), `luaS_newlstr` and `luaS_newudata`
(`lstring.cpp`) and `luaF_newproto`, `luaF_newCclosure` and `luaF_newLclosure`
(`lfunc.cpp`), and lets `luaE_freethread` (`lstate.cpp`) drop a collected thread's stack
mark. `upstream/prototype_charges.hpp` redefines `luaM_growvector` for `lparser.cpp` and
`lcode.cpp` so that each item the compiler appends to a prototype is charged before its
array grows, and `upstream/lvm.cpp` routes `luaV_concat`'s `luaZ_openspace` through a
check of the result string's charge. `upstream/lstrlib.cpp` adds a metered copy of
`str_find`, `gfind`, `str_gsub` and `add_s` with the matcher, below the unmodified
`lstrlib.c`.

## Library surface

Each instance is one Lua state with base (and coroutine), string and table, as FoC. The
same rules apply to original scripts and mods.

- Replaced: `pairs`, `next`, `table.foreach` (canonical order, below), `table.sort` (pure
  comparator), `tostring` (identities), `collectgarbage`, `require` (session manifest).
  `string.find`, `string.gfind` and `string.gsub` are upstream's code line for line with
  charges added (costs, below): results and error messages are upstream's, which the
  `lua_limits_patterns` and `lua_limits_foc_patterns` tests check against the P0 runtime.
  FoC runs upstream Lua 5.0.2 semantics; the metering has no retail counterpart.
  One bound is added to the matcher: nesting deeper than 200 levels raises the ordinary
  error `pattern too complex` (the limit later Lua versions use), because each level is a
  C frame and the instruction budget alone would allow far more levels than a worker
  thread's stack holds. It is a count of levels, identical on every target and thread.
- Forbidden, faulting with `EAWR-SCRIPT-0203` and the function's name: `loadfile`, `dofile`,
  `setfenv`, `string.dump`. `io`, `os`, `debug`, `math` and `package` do not exist, and neither
  does `newproxy` (retail's base library has none, so a stub would make `if newproxy then` differ;
  calling it is the ordinary "attempt to call a nil value" error). Retail FoC also opens the fork's
  `security` library (`crcstate`, `crc`, `dumpstrtable`, `md5`); no FoC script calls it, and it is
  absent here.
- `collectgarbage(limit)` accepts an optional number and does nothing; any other argument is
  the upstream argument error. FoC's `PGBaseDefinitions` calls `collectgarbage(256)` when it
  loads, and no FoC script uses another form; collection is unobservable here.
- `gcinfo()` returns the constants `0, 0`. Retail returns two numbers, the heap use in KB and the
  collector threshold, which differ per run and per peer, so a script must never see them; two
  numbers keep `local used, limit = gcinfo()` working, and a loop that waits for the figure to
  drop ends at once. (A logical-memory figure would be deterministic too, but would freeze the
  quota's internals into script-visible behaviour.)
- `print(...)` is accepted and discards its output into the script log (`ServiceReport::log`,
  code `EAWR-SCRIPT-0218`), never a fault. Retail's `print` calls the global `tostring` on each
  argument and writes the tab-separated text to standard output, which the shipped game does not
  have, so scripts cannot depend on it. Ours never calls `tostring` (that would assign object
  identities and run `__tostring` metamethods) and creates no Lua value, so it moves no identity,
  no logical-memory account and no saved state. Numbers, strings, booleans and nil print as
  `tostring` shows them; tables, functions, threads and userdata (host handles included) print
  their type name. A line is cut at 512 bytes. The call costs one budget unit plus one per byte
  of the full text, the same on every peer. The log is outside authoritative state: never saved,
  hashed or replayed, and the lines of a call that rolls back, or of an instance that faults, are
  dropped. A flood guard per instance reports a line's first 3 occurrences, then each power of
  two with its count (at most 256 distinct lines; further ones share one counter and carry no count), and at most
  `Quotas::staged_diagnostics` lines per instance in one service; surplus lines are dropped, not faulted.
- `loadstring(text [, name])` compiles source text and returns the function, or nil and the
  message, as the base library does. A binary chunk (one starting with the binary signature) faults
  `EAWR-SCRIPT-0207` before the loader sees it, as `require` does: the loader does not verify
  bytecode, so a crafted chunk could corrupt the VM differently on each peer. The compile is
  charged one budget unit per source byte before it runs, so the same text exhausts the budget at
  the same instruction on every peer and worker count (a 4 MB source exhausts the default service
  budget of 4,000,000). The chunk runs in the sandbox's globals, where forbidden names are stubs
  and protected names are read-only, so it sees what any script sees (the compiler's constant table is
  a sandboxed table too, so source that spells `__mode` or `__gc` as a literal does not compile:
  `loadstring` returns nil and the `EAWR-SCRIPT-0202` message). A function `loadstring`
  made has no session module to be recompiled from: a save or state digest that still reaches one
  is refused (the saver names the reason) instead of writing a chunk that cannot load. Scripts
  that run the chunk and keep its result save as usual; keeping the function does not, and the
  lockstep state hash (`sync_hash`) is then refused for the whole scheduler, that is for every
  instance of the session and not only the one that keeps it.
- Every global present before the first script runs (libraries and host bindings) is
  protected: writing it, raw or not, through `_G` or any alias, faults with
  `EAWR-SCRIPT-0201`. The `string`, `table` and `coroutine` tables and every binding
  object's member table are read-only. Binding objects are userdata whose metatable is
  hidden (`getmetatable` returns `"EAWR binding"`). Script-defined globals stay writable.
  Proposed (L-17, not yet implemented; it changes the policy identity): FoC scripts can see an
  engine-created global table `LuaWrapperMetaTable` (the stock pool reset names it), so the
  sandbox installs it as an empty read-only table, and `LuaThreadTable` stays absent.
- Writing the key `__mode` or `__gc` into any table faults with `EAWR-SCRIPT-0202`, so no
  script can make a weak table or a finalizer. lauxlib's own size table for
  `table.getn`/`setn` is internal and exempt; no script can reach it.
- New coroutines inherit the instruction budget hook (upstream starts them without one).

## Keys and canonical order

Table keys may be booleans, numbers, strings, host handles and other references (tables,
functions, threads, userdata); light userdata cannot be a key. The canonical order is
`false`, `true`, numbers ascending, strings bytewise (a prefix first), host handles by
(kind, id), then other references by identity.

**Identities.** A reference receives the next identity of its instance (1, 2, ...) the
first time it is written as a table key or passed to `tostring`, and keeps it for the
instance lifetime; the instance anchors it, so it is never collected. Identities are never
derived from addresses, so the order depends only on the order of script operations.
Removing a key and inserting it again keeps its place. The identity quota (default 65,536
per instance) faults with `EAWR-SCRIPT-0204`. FoC's heaviest script registers 64 distinct
callback functions (a story mission); handles do not use identities, as keys or through
`tostring`.

**Host handles** are interned userdata: equal (kind, id) is one Lua value, so it works as
a table key the way FoC's per-script wrapper cache does. Ids are below 2^37.

**Iteration.**

- `pairs(t)` snapshots t's keys in canonical order when it is called. The iterator skips
  keys deleted since, reads current values, and never visits keys added since. It is
  a C closure, not `next`.
- `next(t, k)` returns the least current key greater than k (the least key for nil),
  whether or not k is still in t; a k without a place in the order is an error.
  `for k, v in t do` uses it, as upstream does.
- `table.foreach` iterates the same snapshot as `pairs`. `ipairs` is upstream.

Fidelity: String-key traversal order in the original game is not verified. This sandbox uses
bytewise canonical order for lockstep; scripts that depend on the order may behave differently.

**Costs.** `pairs` and `foreach` charge n × (⌈log2(n+1)⌉ + 1) instructions for sorting n
keys; `next` charges the n entries it scans, so a `next` loop costs O(n²).
`table.sort` charges the same as `pairs` for its n elements before it copies them, plus the
comparator's instructions.

The table library's C loops run over `table.getn` sizes, which `table.setn` or an `n`
field can set far beyond a table's entries; FoC's table library is upstream Lua 5.0.2's
(debug build). Each loop is charged one instruction per step, before it runs where its
length is known: `table.insert` its moves (n − pos after growing n to a later pos),
`table.remove` its moves (n − pos), `table.concat` the elements it will visit (up to the
first value that is not a string or number, where it raises), `table.foreachi` each call as
it makes it (it stops at the first non-nil result), and `getn` each entry as it counts it
when no `n` field or `setn` size holds the size, so an exhausted budget stops the count. `string.rep(s, n)` charges its n appends, which
an empty `s` makes free of memory. Results and error messages are upstream's.

**Pattern matching** is charged step by step, each step before it is taken, so a
backtracking pattern faults with `EAWR-SCRIPT-0205` within the budget. The units: 1 per
pattern item the matcher visits; the item's length (1 for a character or `.`, 2 for a
`%` class, the whole set for `[...]`) per subject character tested against it, charged as
soon as the item's end is known, so at most one scan of one item runs uncharged; 1 per
character `%b` scans; the capture's length per back reference; for a plain find, 1 per
position tried and the pattern's length per candidate compared; for `gsub`, per
substitution, the replacement string's length and the length of each capture it copies
(`%1`), or for a replacement function the length of the captures passed to it and of the
string it returns, which are copied into the result (the function itself is charged as
code; Lua 5.0.2 has no table replacement). A small `find` costs a few dozen units; `string.find(string.rep('a', 5000),
string.rep('a*', 20) .. 'b')` exhausts the default budget.

**`table.sort`** runs the upstream quicksort on a private copy of `t[1..getn(t)]` and
writes the result back, so tie order is upstream's. While a comparator runs, any table
write (including through a binding) faults with `EAWR-SCRIPT-0206`; upvalue writes are not
table writes. A binding that returns a non-empty list writes a table, so its call fails there
too; a script may catch the error, and the session still saves.

**`tostring`** of a table, function, thread or userdata without `__tostring` is
`"<type>: "` followed by its identity as 16 upper-case hex digits, the shape FoC's `%p`
prints on x64. A host handle prints `"userdata: "`, its kind as 8 and its id as 16
upper-case hex digits (`userdata: 00000001:0000000000000014`), so handle strings sort in
canonical key order. Distinct objects print differently and one object always prints the same.
FoC's `PGBase` formats `tostring(CurrentEvent)`, a function, for every event it pumps
(inside `ScriptMessage`); rejecting it would fault every script that receives an event.

## Modules

The session pins a `ModuleManifest`: logical paths (ASCII upper case, `/` separators; empty,
`.`, `..`, absolute and drive-qualified paths rejected) with their bytes. Its digest covers
the policy identity and each (path, SHA-256 of bytes). `require(name)` follows L-03a: the
exact request string is the `_LOADED` key; the patterns `./?.lua`, `./?.lc`, then each
configured directory's `?.lua` and `?.lc` are tried in order against the manifest; the
chunk runs with no arguments and one result while `_REQUIREDNAME` holds the request, nil
becomes `true`, and failures are not cached. A module that fails to compile ends the
search. A request that matches no manifest module faults with `EAWR-SCRIPT-0207`, as does
any precompiled chunk that is not one of the game's own ([below](#compiled-scripts)).
Compiling is the only place where
identities are not assigned (the compiler's own tables use table keys).

## Compiled scripts

Steam has the game's Lua scripts as source in `64Patch.meg`, over compiled ones in `config.meg`. The older editions (disc,
GOG) have only the compiled ones. Both run on the same VM; the code has no case for an edition.

| ID | Rule | Evidence |
|---|---|---|
| CS-01 | A compiled script and its source are the same program: same constants, instructions, parameters, stack sizes and first lines. | `compiled_scripts_stock` compiles the source with Lua 5.0.2 and compares every script that the install has in both forms |
| CS-02 | A session accepts compiled code only from an archive of the game itself (layers `base` and `expansion`). `script::read_script` looks at the origin when it reads the file, and the bytes carry the answer to the loader in a `ScriptText`. The chunk is converted as in [PGLua chunks](behaviour/pglua-chunks.md) and named like a source module. | CS-01; project policy |
| CS-03 | All other compiled code is refused with `EAWR-SCRIPT-0207`: from a mod's folder or archive (also one that takes the place of a game archive), from any loose file, in `loadstring`, or not in the game's chunk format. A mod must ship source. Lua 5.0.2 checks the instructions of a chunk when it loads one, but the project does not rely on that check against hostile code. | project policy; `compiled_scripts_contracts` |
| CS-04 | Where the engine searches script text for names, it reads source without its comments, and for a compiled script a listing instead: its globals, fields, literals and calls. The answers are those for the source. `t.NAME` and `t["NAME"]` compile alike; a name in capitals that is assigned into a global table is listed as the second form. | `compiled_scripts_stock` compares the answers for every script that the install has in both forms |
| CS-05 | A session module keeps no debug records after it loads: no line numbers and no names of locals or upvalues, from source as from compiled code. So a Lua error has the same text in both (line 0, no local name), and `pcall`, the memory account and the state hash agree. The line numbers of a source module stay on the host's side, which puts them into its diagnostics: an uncaught error's diagnostic names the script, the line and the traceback of the error's place (L-16). No script, save or hash sees them. Loading charges the memory account with the loaded program: its main function, and each prototype with its items and string constants. | project policy; `compiled_scripts_stock` gets the same account for both forms of every script |
| CS-06 | In every digest and identity a script is the program it compiles to (`script::program_digest`): constants, instructions, parameters and stack sizes, without debug records. A script that does not load, refused compiled code too, counts by its bytes. | CS-01; project policy. `compiled_scripts_stock` gets the same digest for both forms of every script, and the same state digests from both forms of the library |
| CS-07 | A script is not compiled again once it is loaded. Its first load keeps the native chunk with the script (`ScriptText::loaded_chunks`), and every later load under the same name, in any sandbox of any thread, takes that chunk. First loads that run at the same time each compile it, and one of their equal chunks stays. The result is the one of a first load: program, memory account, errors with their lines, digests and saves. Two loads neither take nor keep a chunk, because other rules hold for their compile: a `require` inside a `table.sort` comparator, where the compile fails with `EAWR-SCRIPT-0206`, and the restore of a save. Refused code is never kept, and only the sandbox's loader adds a chunk. | project policy (load time); `compiled_scripts_contracts`, and `compiled_scripts_stock` for every script of the game |

So a session on compiled scripts has the state hashes of one on the source. Two source files that differ only in comments or layout
count as one script too. No list of the game's scripts is stored.

The text of a Lua error in a session module therefore names the script but no line and no local variable, on every edition
(CS-05). Chunks of `loadstring` keep both; only source can be given to it.

## Time and randomness

Script time is completed ticks. The session fixes the tick duration as a fraction
numerator/denominator of seconds, both 1 to 2048. During the service of tick T,
`GetCurrentTime()` is (T − 1) × duration rounded once to binary64 and
`GetCurrentTime.Frame()` is T − 1; the first service sees 0.

`ticks_until(seconds)` turns a duration into whole ticks with the exact integer ceiling of
seconds ÷ duration, so a deadline never fires early. Binary64 0.1 s is slightly more than
1/10 s and takes four ticks at 30 Hz. Zero of either sign is the next service; negative,
NaN, infinite and durations of 2^40 ticks or more are rejected by the calling API.

Random words are `random_word(seed, tick, instance, draw)`, a counter-based stream (a fixed
chain of SplitMix64 finalizers), so an instance's draws never depend on other instances or
worker counts. Each instance draws from index 0 in every tick. A bounded draw in [0, b)
rejects words below 2^64 mod b, each rejected word consuming a draw; a unit draw is
(word >> 11) × 2^-53, exact. The test `lua_sandbox_clock_rng` freezes words, draws and a
10,000-word digest. FoC's `GameRandom` API belongs to the tactical AI host, to the
galactic story-script host (below) and, with the story host's forms, to the two scoring hosts (L-59).

**Free stream (RGC-195..199).** A stream also has a second, *free* draw counter: `RandomStream::next_free_word` is
`random_word(free_stream_seed ^ session_seed, tick, instance, free_draw)` (RGC-197a). Retail's free generator is built
once per process with a constant seed and never reseeded (RGC-197), so its numbers depend on what the process drew
before; a replay cannot carry that, and keying the stream by the session seed lets each new game roll its own numbers
while a replay or reload repeats them. The two counters share the one saved `draws` value: the game
stream's in the low 32 bits (all that existed before, so streams that take no free draw have their old bytes and
hashes) and the free stream's in the high 32 bits. The free counter is therefore saved, restored, hashed and rolled
back with the instance, like every other draw, and a free draw never moves the game stream. Retail's free generator is
process-wide; ours is per instance and tick, which keeps the draws independent of the worker count. `register_binding` still refuses `GameRandom.Free_Random`; a host with a
sourced policy binds it through `register_free_random`. A script reads the
free stream only through `GameRandom.Free_Random`; the host that binds it decides when the call uses the game stream
instead (the galactic story host: no-argument form always, every form in a multiplayer game, RGC-195/196).

**Galactic story-script host: the scoring module's definitions (legacy EAWR-7073).** Whenever a story scheduler is made for a scripted campaign
(`create_galactic_story_scheduler`, at a fresh start and again at a restore) the module named by the effective `Game_Scoring_Script_Name`
runs its `Base_Definitions` in a throwaway instance, before any plot script exists (FS-44, WGS-140: a fresh attachment calls
`Base_Definitions` first). `GalacticStoryScripts::load` pins the module and the `Data/Scripts/Miscellaneous/` modules it may require (part
of the content identity). The run has the story host's API set and the campaign's object types (a mod derives its `MOD_ID` from a dummy
type); its globals, tables and required modules never reach a plot's environment. What it sets through `GlobalValue.Set` becomes the
story scripts' starting value for that key (`initial_globals()`): a plot reads it in its chunk, its `Base_Definitions` and its `main`. The
starting values are never written into the registry, so the registry always wins: any key it holds (set by a script before a save, or
restored from one) replaces the starting value, and a restore therefore cannot overwrite a value a plot changed; the restore recomputes the
same starting values (deterministic in the content and the campaign's types) only because they are not part of the saved registry (retail
runs the definitions once and its saved registry carries what they set). A key the registry lacks, never set or removed, answers the starting
value again. A nil write by the definitions starts nothing. The stock module's stats reset sets `Allow_AI_Controlled_Fog_Reveal` to 1, so a
stock campaign with scripted plots starts its story scripts with that value. An absent constant or an unauthored module changes nothing; a
fault in the definitions is a named `scoring definitions:` note (`scoring_notes()`, added to the start notes), never an abort. The module's
`main`/service is not started (legacy EAWR-7075), and the campaign end still mounts the module again in its own sandbox
(`evaluate_campaign_scoring`), so the definitions run again there. AI and object scripts do not read these starting values yet.

**Galactic story-script host: mode and human queries (legacy EAWR-7101, EAWR-7102).** `Get_Game_Mode()` answers `Galactic` (L-51; the story host only
runs in the galactic mode, as in the object-script host). `Player.Is_Human()` on a registered player's wrapper answers whether that
player's seat is human-controlled in the campaign setup (`story_player_human`, the rule the AI perception facts use); an unregistered
player is a named script fault. `SWITCH_CONTROL` never changes it (WGS-136; SWITCH_SIDES is not modelled here). A multiplayer campaign with
seat control answers who controls the faction in the completed world instead (WGS-P10): true from the tick a person takes the faction over,
false once its last person has left it to the computer, true again when one returns. That is saved session state, so every peer, a loaded
game and a replay answer the same; a campaign whose controllers never change answers its setup.

**Galactic object-script host: human seat and messages (legacy EAWR-7964).** `Player.Is_Human()` answers by the same rule as the story host (one shared binding): whether a human controls a registered player's faction, an unregistered player is a named script fault. `Game_Message(key)` takes exactly one string (anything else is a named script fault). The call is a local presentation request (WGUI-115): the localized text of the key, or the key itself without an entry, is queued as urgent advisor text on every player's HUD (the original's call names no player and runs on every machine). It is never saved, hashed or replayed. A battle script's call shows in the battle HUD's advisor popup; a galactic AI script's call is only noted. The planet-upgrade structure scripts (company, agricultural, trade hub, mining) message only a human owner, then despawn their spawner.

**Galactic story-script host: player economy reads and tech effects (legacy EAWR-7132).** `Player.Get_Credits()` and `Player.Get_Tech_Level()`
answer the galactic economy of that registered player (the credit balance and the current tech level; WAS-05, WAS-08), with what the same service has paid and set so far; no published economy, or
a player without an account, is a named fault of that script thread, never a made-up zero. `Player.Set_Tech_Level(n)`,
`Player.Lock_Tech(type)` and `Player.Unlock_Tech(type)` stage no state change from Lua: each stages one `galactic.story_effect` command that
the session's ordered commit applies through the story reward provider, in script order: `SET_TECH_LEVEL` as that story reward with the
player's faction and the level, but held at the player's maximum, `LOCK_TECH` and `UNLOCK_TECH` as list moves of their own. The effect therefore has the provider's journal
entries (native effect kinds `technology` and `production_lock`), place in the step and replay behaviour: a session in native replay applies
nothing from the script, the journal carries it. A level that is not a non-negative whole number, a missing or non-type argument, or a type
the campaign does not register is a named fault that stages nothing. A reward the provider declines is one note per distinct reason
(`<REWARD> from a script not applied: <reason>`), not one per call. Each of the three calls first keeps the command-journal
entry of its effect in the script batch, as a fleet's `Invade` does (WST-57): a call that finds no free entry is an error of the script, stages
nothing and leaves the session running, and no call can use the entry another call kept. A
replay with the scripts counts the room the live game had, so it refuses the calls that the live game refused. The recording says who wrote each entry.
At a nearly full journal the replay of an older recording, which does not, can still
differ: at a technology call that the provider declined, beside a payment that the AI or a
later call can have made; at a second such call after a technology entry that a story reward or a later call can have made; or at a technology
write that neither a script nor a story reward made (the debug console's). A
scheduler without the ordered world host has no batch to keep an entry in; there a full journal is a declined reward with a note.

**Thread liveness and fleet assembly (legacy EAWR-6825, EAWR-6826).** `Create_Thread.Is_Thread_Active(id)` takes one number and answers false below zero and at or beyond the number of slots ever created, true in between, an ended slot included (L-50: a static reading of the debug build, runtime unverified; the stock Underworld campaign tests it after its attack threads end, so it is on the fidelity list); every host with `Create_Thread` binds it. The galactic story host binds `Assemble_Fleet(list)` (WST-98) over the story batch, so units spawned earlier in the same step take part: a table of live units of one fleet, or the fleet itself, at one planet, answers that fleet; a landed unit is lifted into orbit, into the fleet in play or a new one, through the world's own journaled launch, and the call answers that fleet; a list in which nothing takes part (planets, fleets in transit) answers nothing. Units of a second fleet at the planet merge that fleet into the first (the first keeps its identity and is the answer) through the world's own journaled fleet order; a merge the fleet rules refuse is passed over. Units at different planets, a unit of a fleet in transit, a dead object and a wrong argument are script errors. A fleet's `Move_To(planet)` (WST-131/132) answers a movement block over the same batch: each `IsFinished` (which `BlockOnCommand` calls once per resume) holds while the fleet's hop flies or a battle is pending anywhere, orders the next hop through the world's own journaled fleet order, and finishes at the destination, without a path or when the fleet is gone; `Result()` is the fleet. The block keeps only the fleet and the destination in its value, so a save mid-flight resumes it. `Invade()` on a fleet in orbit of an enemy's planet is the local player's invasion order for all its transports when the batch publishes (journaled as story reward operation 8): the plots hear the landing, that player's own fleet invades at the next step, and any other player's fleet lands nothing; otherwise it warns, and an argument is a script error.

**Reads and effects in one service (legacy EAWR-7132).** `Set_Tech_Level`, `Lock_Tech`, `Unlock_Tech` and `Give_Money` apply when the service has ended, but `Get_Credits` and `Get_Tech_Level` answer the new balance and level from the script's own `Give_Money` or `Set_Tech_Level` on, as in the original (legacy EAWR-13530). They ask the service's script batch, as an object script's reads do, so a call that is refused, or a level whose write is declined, changes no answer. A replay that runs the scripts answers the same, also where the galaxy holds the recorded payment and level already. The start of a service is unchanged: it finds the published world, and a level that another service of the step has set is there once the ordered commit has written it. What a script's perception reads, and `Is_Build_Locked`, still answer the world from before the service. The three tech effects keep their script order among themselves and are applied before the plot verbs the same service staged. A Lua `Set_Tech_Level` goes through the same provider as the `SET_TECH_LEVEL` story reward, with one difference: a level above the player's maximum tech level is held at the maximum, however high it is, and only the story reward raises the maximum first. The journal holds the level that was set. That the unlocks and the notice of the new level are otherwise the reward's is unverified. A recording from before that change keeps the levels it holds, one that raised the maximum included; a script of it that read its old level or balance after its own call reads the new one now and can go on differently, while the galaxy follows the recording. `Lock_Tech` and `Unlock_Tech` are not the story rewards (debug build, player wrapper): `Unlock_Tech` takes the type off the build-locked list and adds it to the unlocked list, with no post-check and no tech level change; `Lock_Tech` takes it off the unlocked list and adds it to the build-locked list, and does nothing when it is already locked. The original warns on a call that changes nothing; ours is silent.

**Story host money and despawn (legacy EAWR-7132).** `Player.Give_Money(amount)` and a game object's `Despawn()` are bound in the galactic story host as in the object-script host: each goes through the ordered immediate effects (the credit write with the player's multiplier, the object removal), after the arguments are checked (a player and a number; one object). A story that names `Give_Money`, `Spawn_Unit` or `Prevent_AI_Usage` asks for that ordered service; a story that only names `Despawn` does not, and its call faults by name until one of them is named.

**Galactic story-script host random calls.** The story scheduler of a scripted campaign
(`create_galactic_story_scheduler`) binds the following random APIs separately from tactical AI:

- `GameRandom` and `GameRandom.Free_Random` take the same forms (none: 0..32766 on the game stream, the default span of 65535 cut without a diagnostic; one
  number n: 0..n; two numbers: a..b, either order, both inclusive; numbers truncate). The integer draw is rejection
  sampling on the smallest covering bit mask over 15-bit steps; equal bounds return the bound without a draw; a span
  above 32766 is cut to 32766 with a diagnostic (RGC-198; the release build's cut is unverified). A non-number
  first argument reports `EAWR-SCRIPT-0210` and still draws over the default range, a non-number second argument one
  over 0..first (RGC-195). Arguments after the second are not read (RGC-195a). In a single-player game `Free_Random` with arguments, a non-number first one included, draws from the free
  stream and the no-argument form from the game stream; in a multiplayer game `Free_Random` raises one
  `EAWR-SCRIPT-0217` warning and is the plain `GameRandom` call on the game stream (RGC-196/199). `GameRandom.Get_Float`
  takes one 15-bit draw of the game stream in the forms of L-54 (none: 0 to 1; one number n: 0 to n; two numbers: a to b,
  either order, ends included; equal bounds return the bound without a draw). A non-number reports `EAWR-SCRIPT-0210` and
  still draws: a first one over 0 to 1 whatever follows, a second one over 0 to the first. A third argument is a fault.
- `DiscreteDistribution.Create()` (RGC-190..194) is not a host binding but a pinned prelude module
  (`ScriptScheduler::register_prelude`) that runs in every story instance before its script. The list is a Lua table
  of the script's own state holding the inserted values exactly as passed (identity preserved, no type check) and
  their running 32-bit totals; `Insert(value, weight)` needs exactly two arguments and a number weight (errors store
  nothing), narrows the weight to a 32-bit float and stores nothing for a weight that is zero, negative or NaN, without
  an error. `Sample()` on an empty list returns nothing and draws nothing; otherwise one 15-bit draw of the *game*
  stream (the high 15 bits of one word, the step no-argument `GameRandom` takes too, which draws 32767 again), f = draw / 32767 and u = f x total in 32-bit floats, picks the first entry whose running total reaches u
  (RGC-192, 194). Three natives (`EAWR_Distribution.Weight/Add/Pick`) do the float arithmetic and the draw, so the list's
  save, hash, rollback and 1/2/4/8-worker equality are the Lua graph's own and a large starting roster costs no host
  storage or rebuild. A script can see the natives; nothing relies on them being hidden.

**Galactic story player lookup.** `Find_Player(name)` (WST-90..94) requires exactly one string. Faction names match
without case sensitivity against all loaded factions, including minor factions and factions without a player in this
campaign. It returns the first registered player of that faction in player-ID order, or no values when a known faction
has no player. `local`, in any case, uses the recorded observer's player; a headless session without that observer returns
no values. It does not substitute the script owner or a human player. In multiplayer, `local` always returns no values:
a per-peer local identity inside the lockstep simulation would desynchronize peers. This is a deliberate project
deviation from retail's per-machine local slot (WST-91). The one exception is co-op on single-player rules, where every
human seat holds the same faction: `local` then returns that faction's player on every peer (project deviation, co-op
design D5), derived from the agreed roster and never from a peer's own profile. Unknown factions and invalid arguments emit a
diagnostic, request script exit and return no values; `pcall` cannot cancel that exit request. The current invocation
returns normally, as with `_ScriptExit`.

The host builds this immutable lookup from the loaded faction database, campaign player bindings and recorded
`solo_reference_human` observer policy. Checkpoint reconstruction binds it again before loading script state. Player handles use the sandbox's existing
per-script wrapper registry, so repeated lookups preserve identity, including after restore, and consume no random draws.
A small pinned prelude validates arity and string type before `EAWR_Story_Player.Lookup`; arbitrary Lua graphs never need
host conversion. The native remains visible to scripts. Player wrapper methods remain unbound until implemented from their
own sourced rules.
The tactical/AI `Find_Player` in `src/script/foc/plan_bindings.cpp` follows WST-90..94 as well: a battle's setup lists the
content's defined factions. The galactic AI host uses the same binding without that list, so there an unknown name answers nil.

## Scheduler

`ScriptScheduler` owns instances with stable nonzero IDs. Bindings are registered before
the first instance; a binding whose top-level name is an infrastructure object or a global
the sandbox installs (`Sandbox::installs_global`, read off a freshly opened sandbox: the
base, coroutine, string and table libraries and their replacements) is rejected with
`EAWR-SCRIPT-0210`, never installed over it. `create_instance` opens a sandbox, installs the infrastructure and
host bindings, seals the globals, and runs the root module's chunk under the service
budget; a failing chunk leaves no instance. Output a chunk stages is committed with the
next service.

**Events.** An event has the key (tick, producer system, entity, producer sequence) and
is delivered in key order. The simulation submits events for future ticks with producer
IDs from 16. Scripts post events (producer 1, delivered the next tick) and start timers
(producer 2, key tick = the deadline), so timer ties resolve by deadline, instance and
registration order. A `dispatch` event calls the handlers registered with
`Register_Event(name, f)` with the L-32 restart: after a handler changes the registration
list, the scan restarts at the first handler not yet completed. A `thread_signal` appends
the named global and a parameter to one thread slot's callback and parameter queues
(L-30/L-31); `GetEvent`, `GetEvent.Params` and `GetEvent.Reset` read them, so the two
queues skew exactly as in FoC.

**Threads** follow FoC's thread pump (debug build) and L-20 to L-26. `Create_Thread(name,
param)` returns the next slot number (never reused); the slot's function is the global's
value at creation, and the parameter reaches only the first resume. A pump visits slots in
ascending order and re-reads the slot count, so a thread created during a pump runs in the
same pump (debug build; Focumentation: Lua Commands says "next frame", which holds only for a
thread created outside a pump, L-27). After each resume the pump reads the topmost value the thread left (L-23 as
corrected from the FoC debug build in the Lua, AI and camera behaviour audit): `true` keeps the slot, anything else or an
error ends it. Retail does not tell a yield from a return, so a thread that returns `true`
keeps its slot and starts its function again, without its parameter, on the next pump; a
multi-value yield is decided by its last value. This is one policy point,
`keep_slot_after_true_return` in `scheduler.cpp`, pending the runtime check RO-4 (camera and audit rig observations);
false gives the P0 rule (a normal return ends the slot). `_ScriptExit()` ends the pump after the current thread
and removes the instance after the tick, keeping its output. `GetThreadID()` is -1 outside
threads; `ThreadValue(name)`, `ThreadValue.Set(name, value)` and `ThreadValue.Reset()` keep
string-keyed values per thread, as FoC's `ThreadValue`. Reading and setting do nothing outside
threads; `Reset` takes no key, ignores any argument, clears every thread's values and also
works outside threads (debug build, L-28; Focumentation: Lua Commands describes a one-key reset,
which FoC does not do).

**Uncaught errors in the GC profile.** An uncaught Lua error ends the thread or call that raised it, keeps the engine calls that
resume already made (only the failing call's own output is discarded) and leaves a diagnostic. The instance itself keeps running: AI providers, story and object scripts
alike end only the failing thread or call, so a handler that calls one unimplemented function, or indexes one nil value,
costs that call, not every later one, and never stops a player's AI (owner rule, 2026-11-24). An AI plan whose last
thread ended this way has no live thread and ends at its next pump (PL-42); its goal system picks other plans.
(`SessionConfig::retire_on_lua_error`, a host policy that is not saved; the scheduler's default still retires, for
hosts and tests that ask for it.) A budget or quota fault retires the instance either way. A story sub-plot whose script was retired, or had a thread end in an uncaught error, releases
the control locks its plot set, since nothing will unlock them; a script that only finished keeps its plot's locks. The
service reports the instances that had a thread fail (`ServiceReport::thread_failures`, ascending instance ID) so the host
can do this.

The diagnostic names the thread (`thread <slot>: <cause>`). A failing call that repeats (an event or timer every tick)
reports its first three occurrences, then each power-of-two occurrence with `(occurrence N)`, at most 256 distinct
sites per script; the counts are not saved or hashed. The main thread is an ordinary thread: when it errors and no
other thread lives, the script keeps its handlers and is not retired, and the story host removes a script left with
no live thread exactly as it removes one whose main thread returned.

*Named assumption (story and object scripts do not retire).* The choice to end only the failing thread, not retire
the script, comes from ticket (legacy EAWR-6705) and the script-host review; no retail capture of a story script that raises an
error shows what the original engine does with the script afterwards. It is the least destructive reading
(`retire_on_lua_error` flips it per host) and is revisited if a capture shows otherwise. Recordings made before this
change in which a story or object script raised an error replay differently: the script used to be retired.

**One service.** For tick T: serially route due events to their instances in key order;
then service every instance (the inbox in order, then the thread pump); then serially commit
in ascending instance ID: commands in (issuer, sequence) order, posted events and timers
into the pending set, diagnostics; finally remove exited and faulted instances and drop
events addressed to them.

**Transactions.** Every resume, handler call and timer delivery is a transaction over the
instance's host state: staged commands, posts, timers, their sequence counters and the
random draw index. By default a Lua error rolls them back and reports `EAWR-SCRIPT-0211`.
The tactical and galactic hosts (AI plans, story and object scripts) instead retain output from successful calls before the
error, as the original applies each engine call when it is made (retail Lua console check: Give_Money and Despawn
followed by an error in the same chunk both stayed applied); a failing
binding rolls back its own output. The thread ends, as in FoC. The Lua heap is not rolled back.

**Budget and quotas** (session settings; defaults): 4,000,000 instructions per instance
and service, checked every 128 instructions; 65,536 identities; 4,096 thread slots;
65,536 queued events (callbacks and parameters) and dispatch restarts; 65,536 pending
timers; 65,536 registrations; 64 MiB of logical memory. Exhausting one is a fault: it is sticky (every following
instruction raises again, so `pcall` cannot absorb it), the instance stops at once, its
whole tick output is dropped, the instance is removed, and a diagnostic names it. The same
counts on every target, so every peer faults at the same instruction. An unprotected Lua
error outside any protected call (the Lua state itself failing to allocate) aborts the session (`EAWR-SCRIPT-0209`); the
scheduler then refuses further work. A C++ exception out of a binding does not: it fails that
instance with a diagnostic (`EAWR-SCRIPT-0211`, "a binding failed on the host"), like an uncaught Lua error, on
the partitioned and the ordered immediate service alike.

**Host-side work.** A binding call does work the script's own steps do not show, so it is charged too, in
deterministic units, to the same instruction budget: one unit per value and per byte of every argument crossing
into the host, of every result handed back, of every staged command, posted event and diagnostic, and one unit per
world record a query scans (the galactic `Find_All_Objects_Of_Type` over a batch visits only the rows its type or owner filter can name, from an index of the published world built once per service, plus the batch's own creations of that type or owner, which are kept until its next write; a category or property filter alone visits every actor). A loop of large calls therefore
ends at the budget (`EAWR-SCRIPT-0205`) after a bounded amount of host copying. Staging is capped by count as well,
per instance and service: 4,096 commands, 4,096 posted events and 1,024 diagnostics (`Quotas::staged_*`). Reaching the
command or event cap is the logical-quota fault (`EAWR-SCRIPT-0208`; the diagnostic names which one). A diagnostic past its cap is dropped and the script goes on, as a log line costs a script nothing in the original: one line says that lines were dropped, and the first line of each code is always kept (Halo's start script hands every unit it placed to the AI and draws one warning for each of the human's, over a thousand in one service). The galactic story host raises the cap to 32,768 (commands and staged presentation requests), because selector-style menu scripts re-click every button on each choice and the original has no per-service cap (Tactics Reborn's selector stages 5,564 commands in its busiest service). Presentation requests the host marks as coalescing (the story GUI calls) replace an earlier request of the same key, so they count once per call kind and component; a presentation request past the cap is dropped with one warning diagnostic per service, not a fault. The caps are fixed limits of the host and are not saved. An
instance's immediate native actions apply in place on one private copy of the chain's shadow, kept in an action log:
a refused action or a rolled-back call rebuilds that copy by replaying the log, so a service of k actions copies the
shadow once, not k times. Every copy is charged by what the state reports it copies (`ImmediateEffectState::clone_units`,
at least one unit; the first copy of a service, a rebuild after a refusal and a rebuild after a rollback alike) and every
replayed action by one unit; a rebuild to the base itself is free. A binding that scans host records beyond what it returns
charges them through `BindingContext::charge_host_work` (the plan-side object search charges the units of the view it
visits). The units are counts, never wall time; the measured cost of a unit is recorded in the PR that set the weights.
The budget is per instance and service, so a tick's total is at most the number of serviced instances times the budget.
A service's reported load (`InstanceLoad`) stays the script's own steps: the host work charged beside them is left out,
so costs recorded before the charges keep their meaning. `host_work_peaks()` (the largest commands, posts, diagnostics and
host units one instance used in one service, per scheduler label) is a diagnostic table of the process: nothing in a
simulation reads it, and it is neither saved nor hashed.

**Memory quota.** Each instance's Lua objects are counted in logical bytes, owned by
the simulation: fixed sizes that are the same on every target and do not depend on the
allocator, on table or stack capacities or on when the collector runs. A string is 32 +
its length; a table 64, plus 32 per non-nil entry; a closure 32, plus 8 per upvalue slot
of a Lua closure and 16 per value of a C closure; an upvalue 32; a userdata 40 + its
payload; a thread 8,192, which covers 512 stack slots, plus 16 per slot above them; a
prototype 128, plus 8 per instruction (with its line information), 16 per constant and 8
per child prototype. Records of local variables and upvalue names do not count.

The account is the last measurement plus what was charged since. Charges come before the
object exists: every string a script operation asks for (whether or not an equal string
is already interned), every new table, every write into a nil slot of a table, every
closure (a Lua closure's slots are charged as if each opened a new upvalue), userdata and
thread, every prototype `loadstring` creates and each item it appends to one, and at
every call the running thread's stack above its high-water mark once it is past the
allowance. A concatenation (`..`, and `table.concat`, `string.rep` and `gsub` results,
which concatenate through it) checks its result string's charge before it allocates and
fills the buffer for that string, so a result over the quota faults first. A measurement
walks the graph reachable from the registry and the main thread over the edges the save
follows ([persistence](lua-persistence.md)), and from a prototype also to its nested
prototypes, constants and source name, and sums the sizes above; it runs at the end of an instance's service once half the last
measurement (at least 256 KiB) was charged since, or when a stack went past the
allowance, so garbage stops counting and the walks cost a fixed share of the charges.
A save and its load hold the same graph, so they measure the same; both numbers are
saved.

The quota is exceeded when the account passes it, at a charge or at a measurement; that
is a fault like the others (`EAWR-SCRIPT-0208`, "memory quota exhausted"), raised at the
charge. Where raising would unwind host code (host pushes outside a protected call, a
binding's body) the fault is recorded and raised at the next instruction or when the
binding returns. The account bounds live memory from above: garbage made since the last
measurement still counts, so a script that keeps close to the quota and churns can fault
before its live objects reach it.

**Workers.** The instance service runs as one partitioned phase, `script-instances`
(`executor.execute_phase` with `sim::tick_partition_count` and `sim::partition_range`; the
phase map in [simulation](simulation.md)): 64 contiguous ranges of the instances in ascending
ID for every worker count, each
instance on one thread at a time, reading only its own state and staging only its own
output. An instance's memory measurement runs in its own range after its service. Bindings must be thread-safe and may only use their `BindingContext`.
`lua_sandbox_workers` runs the representative scenario on the `platform::ThreadWorkerAdapter`
pool with 1, 2, 4, 8 and the hardware worker count, reversed
instance creation, a shifted heap and several process locales, and requires identical
per-tick digests and command streams. `state_digest()` covers the scheduler state and every
instance's global data in canonical order; it is a test digest. The authoritative hash is
`state_hash()` over the canonical save ([persistence](lua-persistence.md)).

**Object turn.** `ScriptScheduler::service_turn(executor, instances)` services only the
given object-script instances inside a tick, before that tick's barrier `service()`. It delivers their
due events, pumps their threads on the same `script-instances` phase and commits their commands,
posts and timers in ascending instance ID. A fault (budget, quota or script error) drops only that
instance's turn output and removes it. `completed_tick` does not advance, and the barrier service of
the tick still runs. The turn draws from the key `tick | turn_random_domain` (bit 62, above every
script tick) on the instance's single draw counter, so a turn and a barrier service of one tick never
use the same random key, also across a save and load between them; commands and posts continue the
instance's own sequences, so event keys cannot repeat either. The call refuses an unknown or non-object
instance, a duplicate, the GC and query clocks and an immediate-effect host (`EAWR-SCRIPT-0210`)
without changing state. `lua_sandbox_scheduler` and `lua_sandbox_workers` cover subset equality,
the key domains, save/restore between turn and barrier, faults and quotas, and 1/2/4/8 workers
with reversed partitions and request order.

## Command routing

`ScriptedTacticalSession` (`tactical_bridge.hpp`) runs one tactical session with its
scripts. A tick: submit the local players' input with the keys it carries (UI-07
`CommandScheduler::take`); submit the previous service's script commands in commit order;
step the world; service the scripts on the same executor. Scripts therefore see the tick
they follow. Ordinary commands execute in the next tick. Object instances instead run at the
in-tick object turn (SOS-42), after ability service and before tracking: ability commands become
recorded uses at that seam, while their other verbs retain the next-tick route. Both services
merge ordinary output in (issuer, sequence) order before routing or saving. Initialized objects
are deferred at the barrier, including callbacks, so a turn never services them twice.

A script command becomes a tactical player command through the translator registered for
its verb (the tactical AI host registers FoC's), a pure function of the command that names the issuing
player, the units and the payload; script numbers cross into Q24 through `to_fixed`. The
key is the router's: the next tick to execute and the issuer's next sequence, one past the
latest key the world accepted from either path, so a player's UI input and its script share
one sequence without collisions. A translator checks the arity and types of the arguments
and crosses ids through `to_exact_integer`; a verb without a translator, a failed
translation (one that throws included) or a command the world refuses (an undeclared
issuer) is dropped with `EAWR-SCRIPT-0214`, reported with the tick it was input to, and
leaves the world and the issuer's sequence untouched; refused player input is reported and
dropped too. A unit id that names no live unit is not a drop: the unit can die between the
service and the tick, so the world rejects that order when it executes it. Each script command is
routed exactly once and enters the world's replay like any player command, so a headless
replay of `record()` reproduces every world tick without a script (`lua_bridge_routing`).
The tick's hash is `authoritative_state_sha256` over the world and script hashes; the live
session turns it off (`set_authoritative_hash`, off-thread script hashing) and asks for the script hash only on
request, since it reads only the world's hash. A failed
world step or script service is terminal.

Presentation reaches authoritative scripts only through this input: `step` is the only
call that services the scheduler, and UI state enters only as player commands, so hover,
camera and HUD state cannot resume a script or draw from its random stream.

## Diagnostics

| Code | Meaning |
|---|---|
| `EAWR-SCRIPT-0201` | write to a protected binding or a read-only table |
| `EAWR-SCRIPT-0202` | weak table or finalizer key |
| `EAWR-SCRIPT-0203` | forbidden function, unorderable key or value without identity |
| `EAWR-SCRIPT-0204` | identity quota exhausted (fault) |
| `EAWR-SCRIPT-0205` | instruction budget exhausted (fault) |
| `EAWR-SCRIPT-0206` | table write inside a `table.sort` comparator |
| `EAWR-SCRIPT-0207` | module not in the manifest, invalid path or precompiled chunk. Also the load note for a `data/scripts` file the data identity read left out (unreadable, or a path the manifest cannot name): the read and the game go on, and the skipped path and reason enter the script-manifest digest (owner rule 2026-12-08; retail reason unverified) |
| `EAWR-SCRIPT-0208` | thread, event, timer, registration or memory quota exhausted (fault) |
| `EAWR-SCRIPT-0209` | session abort: an unprotected Lua error, or a host failure after the world began to change (publication) |
| `EAWR-SCRIPT-0210` | invalid host request (binding name, event, timer duration) |
| `EAWR-SCRIPT-0211` | script error in a thread, handler or timer (rolled back) |
| `EAWR-SCRIPT-0214` | script command not routable: no translator, failed translation or refused by the world |
| `EAWR-SCRIPT-0215` | missing or unbound host API; the call faults with a named diagnostic |

## Load

`lua_script_bench` steps the representative scenario (`tests/script/authoritative/scenario.hpp`:
per instance a PGBase-style sleeping thread that scores and sorts up to 24 units, formats a
debug line and draws random numbers, a second thread that updates a handle-keyed table,
function-keyed timer tables serviced with `pairs` on every pump, and events every seventh
tick) at 30 Hz and prints the per-tick service time. On the rig (Core i7-4790K), 3,000
ticks after 30 warm-up ticks:

| Instances | Workers | Median | p99 | Maximum |
| --- | --- | --- | --- | --- |
| 64 | 1 | 0.18 ms | 0.40 ms | 0.64 ms |
| 64 | 4 | 0.07 ms | 0.15 ms | 0.20 ms |
| 64 | 8 | 0.07 ms | 0.14 ms | 0.19 ms |
| 256 | 1 | 0.91 ms | 2.44 ms | 5.43 ms |
| 256 | 4 | 0.29 ms | 0.76 ms | 1.09 ms |
| 256 | 8 | 0.24 ms | 0.59 ms | 0.89 ms |

The design budget (total Lua p99 at most 3 ms per 30 Hz tick) holds for 256 instances even
on one worker, though the single-worker maximum is above it. The worker rows run on the persistent simulation worker pool
pool (`platform::ThreadWorkerAdapter`); 8 workers are the rig's four cores with SMT. This
scenario is heavier in table work than in arithmetic; the soft-float share of Lua time is measured by
`lua_numeric_bench`, about half for arithmetic-heavy code. The tactical AI host measures the real FoC
AI load.

## Transactional immediate effects

A host can opt a bounded native script set into `set_immediate_effect_host`.
The default scheduler, including tactical scripts, keeps its partitioned
instance phase. The opt-in set runs on the owner thread in ascending instance
ID order because campaign credits, funding notifications and created object
identities share one native state. This is an ordered script action phase,
not an additional world entity service. The host supplies an explicit maximum
instance count; each instance retains its instruction and memory budgets.
The galactic manager exposes this through `Capabilities::immediate_effects`
and `immediate_instance_limit`; both must be supplied together. It binds the
runtime provider before its services attach or resume Lua instances.

`ImmediateEffectHost::capture` supplies an isolated shadow, including every
mutable notification consumer. `BindingContext::apply_immediate` clones that
shadow before an action and installs the result only on success. A failed
action cannot leave partial writes, including when Lua catches its error.
`query_immediate` reads the current shadow, so a read immediately after a
successful action sees its result. Handler and coroutine-resume marks retain
the preceding shadow. Ordinary Lua failure restores that mark; a quota fault
discards the instance's entire service. Later instances see only successful
earlier instances in canonical order.

One atomic host publication follows successful native service, before the
scheduler publishes staged commands. A host that refuses a publication before changing anything
(any failure code except the session-abort one) drops that chain's batch and retires, with a diagnostic, the
whole chain: an instance after a contributor ran against the dropped effects and one before it shares the
batch's chain. A refused publication with no contributor (a census release alone) retires nobody. The session goes on.
A failure after the host began changing the world, or an exception while publishing (memory exhaustion in the
host, an internal invariant of the world), stays terminal: the world is then no longer the one the replay journal
describes. Failing to capture a shadow or to select a chain scope throws the same way: a capture fails only when the world
has already failed or its bounds were invalid when the host was installed, and the chain selection is a seam with no
production producer. The world host admits its own limits per
action, so a script that would overfill the command journal gets an ordinary error for that action rather than
meeting the limit at publication. Successful root chunks publish their
effects at creation; a failed chunk publishes nothing. Shadows are ephemeral:
save/load retains the runtime host, while the campaign owner saves and hashes
the published native state. Providers must clone only private mutable state,
share immutable inputs, and keep queries read-only; callbacks may never write
through to the live campaign. Providers should count their copied and applied
work deterministically and bound native action requests independently of the
Lua instruction budget.

The GC `NativeActions` adapter uses a sparse campaign shadow: cash copies the
written account and initialized funding ledger; magic copies the staging
planet's presence/production rows and orbital inputs. Completed campaign
inputs and prepared placements remain shared across rollback marks. Selection
of orbital inputs runs partitioned, and publication applies new entities in
request order with one snapshot refresh. It does not clone an ECS registry for
each Lua action. Native request work counters are independent of worker count.

Galactic `Give_Money` and the following `Get_Credits` use that shadow, including
negative deltas, the selected positive multiplier and the account cap (WGA-100).
Magic `Produce_Force`/`Build_All` also expose the created unit list, count and
object validity/type/owner/position before returning. Their staged command
adopts those identities into the existing task owner; later execution finishes
the production block, without creating a second force. This preserves the
request/completion distinction in GFS-A13 and GFD-A08 of
[the GC AI schedule](behaviour/gc-ai-frame-schedule.md).

The installed `galactic_ai_execution_stock` case uses real Normal campaign
accounts and stock placement with a harness-owned magic plan and Lua observer:
its `Give_Money(6000)` returns before the next `Get_Credits` reads 6000 from a
zero balance. It also covers failed-handler cash/placement/frontier discard,
same-call created handles, repeated production and later block completion on
1/2/4/8 workers. Natural plan activation and the separate scheduled-spawn-list
owner remain composition dependencies.

## Open items

- The game build's live session does not run scripts yet; hosting `ScriptedTacticalSession`
  on its simulation thread, world events as script events, and the story-driven HUD outputs
  (`FLASH_GUI`, `FORCE_CLICK_GUI` as immutable presentation messages whose clicks enter the
  command path once) come with the tactical AI host's bindings and the Lua HUD presentation bridge.
- FoC's per-object service gate (`ServiceRate`, `LastService`, L-29; a first offset drawn from the
  sync random stream) and the tactical `GameRandom` belong to the tactical AI host with the object script bindings.
  (The galactic story host binds its own `GameRandom` per RGC-195/198; the tactical and AI hosts keep their own
  forms with arguments and share its draw for a call without arguments or with a non-number first one, 0 to 32766, in
  `GameRandom` and `GameRandom.Free_Random`; these hosts have one stream for each instance, so `Free_Random` takes it in every form.)
- The memory quota is per instance; a session-wide total (many instances each near their
  quota) is not bounded.
- Mod gap (LuaJIT evaluation scan): Fall of the Republic's EaWX cross-plot serialiser round-trips values
  through `string.dump` and `loadstring`. Since v4 `loadstring` of text works, so tables, strings
  and numbers round-trip; a function value still faults at `string.dump`, which stays forbidden
  because nothing could load its output (unverified whether the mod's tactical scripts store one).
  Saving a function that `loadstring` made is the second gap, under the library surface. Neither is
  widened without evidence from a sweep.

## Managed native handle ownership

WGA-471/472 provide an opt-in census for galactic markup handles. At an eligible successful completed scheduler invocation, surviving Lua roots and queued host values retain ownership across all instances. Private userdata interning, identity anchors and the weak size cache are excluded as roots. A visited-object walk includes table keys/values, closure upvalues, registry callbacks and coroutine stacks; dead cached containers cannot keep their native contributions alive. Instances with no cached userdata of the managed kind skip the graph walk.

Native inventory and releases use private operations on the existing immediate-effect shadow. Release commits in stable native-ID order with the same atomic publication as ordinary script writes. Any rolled-back script call or quota fault suppresses collection for that invocation. VM destruction never calls the native host. An explicit host root supplier retains aliases in bridge command queues. Ordinary host observation copies do not own a native handle unless explicitly registered.

The galactic policy visits completed invocations 64, 128, and so on. The fixed interval reduces recurring graph-walk work; the already-saved completed-invocation counter preserves its phase across load. An orphan remains until the next eligible clean invocation. The interval participates in session identity and never adapts to wall time or allocator state. Graph object/edge/physical-entry counters and elapsed time are diagnostic outputs only. The default and tactical profiles do no census and preserve their encoding.

Host global inspection uses a raw lookup and preserves the Lua stack and logical memory charge. Looking up a scheduling field during a rebuild therefore does not consume script quota or alter canonical checkpoint bytes. Script-created strings keep their existing allocation charges.
