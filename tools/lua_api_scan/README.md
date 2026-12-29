# Lua API coverage scan

Static scan, no Lua execution and no build: which engine functions the Lua scripts of every supported mod call, in
which host they run, and which of those the host does not bind. It answers "which mod script breaks at start because
a host lacks a function" before a player finds it. The generated result is `docs/lua-api-coverage.md`.

```
python -m tools.lua_api_scan --workshop-root <folder with one dir per workshop id> --stock-root <unpacked stock view> \
    --out-dir <absolute dir> [--profiles remake-chain,raw] [--check-baseline | --update-baseline]
```

`--roots <file>` maps layer ids to directories instead (see `roots.example.json`; `EAWR_LUA_SCAN_ROOTS` works too). The
mod list is data: `scan_config.json` profiles, with layers from `docs/tag-coverage/coverage-profiles.json`.

## How it works

1. **Collect** (`collect.py`): per profile, the effective `data/scripts/**.lua` (mod layers, leaf first, over stock).
2. **Extract** (`extract.py`): calls through the shared Lua parser (`tools/inventory/lua_calls.py`), with the enclosing
   function. A call on a local variable, a table field or another call's result (`unit.Move_To()`, `state.unit.Move_To()`,
   `list[1].Move_To()`) is recorded by the name of the called function. A function the scripts put in a table themselves is
   theirs, not the engine's, but only when the proof is simple and complete (`ownership.py`, see below). A call without that
   proof is reported like any other. A script the strict parser rejects, for example one cut off in the middle, falls back
   to a token reader: it is counted as approximate, and its error is listed in `parse_diagnostics` of the JSON, in `matrix.md` and on the error output.
3. **Hosts** (`scan_config.json` `script_classes` and `hosts`): a script root belongs to a host by its path, with two
   data-driven refinements: story scripts count for the galactic story host only when a campaign loads them (`story.py`, below),
   and GameObject scripts only when an XML file names them (an upper bound for the galactic object host). A script's calls
   include its literal `require` closure; a require opens the file its whole name gives under the host's
   `script_directories`, so two modules named `init` in different folders stay apart. A module those directories do not hold is
   reported as not found, and followed when another script folder has it.
4. **Bindings** (`bindings.py`, `cxx.py`): what a host binds is read from the C++ registration sites listed in its row
   (file, optional function, registrar lambdas, `follow` helpers, name lists, the scheduler's infrastructure table, and configured Lua prelude method assignments) and the
   list of names the host registers as fault-by-name stubs. The four tactical rows (object, space plan, story, evaluators) share one scheduler and read the same sites; the ground row
   has no bindings and is parked, so its demand is reported only. Adding a host is adding a row.
5. **Matrix** (`scan.py`): per host x function x profile: call sites, scripts that call it themselves and through a
   library, stock versus mod sites, severity, timing and how many mods it blocks. Timing is `load` (script top level), `start`
   (reachable from the start functions through direct calls and `Create_Thread` literals) or `recurring` (events and ticks).
   Severity: load/start critical, recurring high, ground-battle-only parked. Calls proven to reach a function of the
   scripts (see below), the Lua standard library and `intentionally_unbound` names are never gaps.
6. **Runtime cross-check**: `runtime_unbound` in the config lists names a live run reported unbound; each must appear in
   the static result or carry an explanation.

## Which story scripts a campaign loads

`story.py` follows the game's route, each file looked up in the profile's effective view (a mod's file replaces the stock file
of the same path):

1. `Data/XML/CampaignFiles.xml` names the campaign files. (Without one, every XML file is read as a campaign file, and the
   report says so.)
2. Each campaign names plot files: `Rebel_Story_Name`, `Empire_Story_Name` and `Underworld_Story_Name` hold one file, and
   `Story_Name` holds a list of faction and file pairs.
3. A plot file's `Lua_Script` belongs to the next `Active_Plot` or `Suspended_Plot`.
4. The script is `Data/Scripts/Story/<Lua_Script>.lua`, folders included.

The result covers every campaign and faction, so it is an upper bound for one game. Files that a campaign, a plot or a require
names and no layer holds loose are listed at the end of `matrix.md` and on the error output, because they may sit in an archive.

The merged stock view has one registry, the expansion's. Campaigns only the base game registers, and the demo campaigns no
registry names, are therefore not galactic story demand; their scripts still count for the tactical story host.

## When a call is the script's own

All of this must hold, over every script that can see the variable (for a global one: the whole `require` closure). All uses
are collected before anything is decided, so the order of the statements does not matter.

- The function is called on the variable itself: `Table.Name()`, `Table:Name()`, or on `self` in a method of the table.
- The variable is only ever given a table constructor (`Table = Table or {}` included).
- Every value written to `Table.Name` is a function, and stands there under a literal name.
- Nothing else is done with the variable than reading, calling or writing its fields and comparing it. A write with a
  computed key, a second name, an argument, a result, an entry of another table, a loop over it, `rawset`, `setmetatable`,
  `Table:Name()` where `Name` is not a method and a method defined on `self` (`function self:Name()`) all end the proof.
- A global table is not one the host may supply: a name of the original's registration list, a `wrapper_variables` name of the
  config (`PlayerObject`, `Target`), or in an AI plan a task force (`Name` beside a function `Name_Thread`). What the scripts
  write there is often only a fallback that never runs.
- For a global table, no script of the closure uses `_G`, `getfenv`, `setfenv`, `load`, `loadstring`, `loadfile`, `loadlib`,
  `dofile` or `debug`, requires a computed name, requires a module the scan cannot find, or fails to parse. The stock library
  `PGBase` uses `_G`, so scripts that require it have no proven global tables. `debug` ends the proof for local tables too.

The parser counts every use of a variable and takes back the ones listed here, so a use nobody thought of ends the proof.

A function called by its own name (`Helper()`, `fire()`) is the script's own when its variable is only ever given functions
written in place, and a global one is not a name the host may supply. `local f = Helper` followed by `f()` counts as a call of
`Helper`. Writes through `_G` and the like are not considered for a global function.

## Baseline and CI

`baseline.json` holds one `profile|host|kind|name` key per non-parked unbound call. `--check-baseline` exits 1 when a key
is missing from it (a new unbound call), and lists keys that no longer occur (drop them with `--update-baseline`, which is
what a binding fix does).

What CI checks today (CTest `inventory_contracts`, `tests/inventory/test_lua_api_scan.py`): the whole scan on a small
synthetic fixture against the real binding tables, the `--check-baseline` mechanism against a temporary baseline, and that
the committed `baseline.json` is well formed, sorted, names only profiles and hosts the config has, and lists no name the
host tables bind now. CI cannot compare the committed baseline with the installed mods: they are not on the CI runners.

The gate for new unbound calls in the real mod stack is therefore a **manual run, until a host that holds the mods
schedules it nightly** (no workflow does yet). Command for that host (exit 1 on a new unbound call):

```
python -m tools.lua_api_scan --workshop-root <workshop folder> --stock-root <unpacked stock view> \
    --out-dir <absolute dir> --check-baseline
```

Run it after any change to a host's binding tables or a mod update, and refresh with `--update-baseline` in the same
change that fixes a gap.

A change that binds a script function refreshes both stored lists, then reads the diff:

```
python -m tools.lua_api_scan --workshop-root <workshop folder> --stock-root <unpacked stock view> --update-baseline
python -m tools.lua_api_scan.surface
```

The first needs every mod of every profile installed (a missing profile's rows are dropped). With `--baseline-scope present`
only the profiles whose layers are all installed, over a stock game, are compared or rewritten; the rows of the others,
a partly installed chain included, stay as they are and the run names those profiles. Its diff should only remove
rows; an added row is a call no host binds, or a registration the reader cannot see (add the helper to `follow` in
`scan_config.json`). The second rewrites `bound_in` in `plan/inventories/lua-engine-surface.json` and needs no mods.

`plan/lua-gap-plan.json` and the never-called lists of the engine surface follow the baseline. After an update, with the
`--out-dir` of the same scan:

```
python -m tools.lua_api_scan.gap_plan --matrix <out dir>/matrix.json
```

It adds the new names to the row of their family, or opens a row with the figures of the matrix, drops the names that left,
and numbers the rows again. The figures of the existing rows and the two notes are not touched.

## Limits

- Bindings are read statically: a registration behind a helper that is not in `follow`, or one made from a runtime table,
  is invisible and shows as unbound (the safe direction). A shared registration function is counted for every host that
  calls it, even where a flag would skip part of it.
- Method calls are matched by method name, not by handle type.
- A call with no static name (a function held in a parameter, `handlers[i]()`) and a require of a computed name cannot be
  checked. They are counted per host and reason in `skipped_calls` of the JSON, in `matrix.md` and on the error output.
- A method of a script class that shares its name with an engine method counts as an engine call when the proof above fails,
  which it does for most class libraries. The call is then also counted in `skipped_calls`, as "function of the scripts that
  something else may replace". So is a call of a function a mod defines under the name of an engine function.
- A name in a host's `name_lists` (for example the story host's `implemented` list) is trusted as bound without a
  registration site: the host defines such names in Lua text of its own. A name wrongly listed there would show as bound.
- A literal `dofile` is followed like `require`; a computed one is not.
- A loop over a braced list of names that registers each one is read (braced or one-statement body); a name table built
  at run time is not.
- Timing is inferred per call site: a function is `start` only when direct calls or `Create_Thread` literals reach it from
  load or `Definitions`; state functions registered with `Define_State` count as recurring. A cell's severity is that
  profile's most severe call site; the row-level severity is the maximum over profiles.
- Scripts that exist only inside archives are not scanned.
