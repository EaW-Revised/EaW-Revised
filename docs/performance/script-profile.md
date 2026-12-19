# Per-script cost profile of the Lua scheduler (`EAWR_SCRIPT_PROFILE`)

A diagnostic for mod authors and for the performance work (legacy EAWR-10939): which script costs what in the authoritative Lua
scheduler, broken down by host API call. Off by default; with no switch every hook is one relaxed atomic load.

## Switch
Set the environment variable `EAWR_SCRIPT_PROFILE=<path>` before the process starts (viewer, `sim_headless`, any test
binary). The report is written when the process exits normally: `<path>` (JSON) and `<path>.txt` (a table).
It never reads or writes simulation state, a hash, a save or the network, and it adds no option or setting.

## What it counts (per script = the instance's root module)
- **service turns** of its instances: calls, wall time, the worst turn; split into the host API calls inside, the sandbox
  built-ins inside (`pairs`, `next`, `table.foreach/foreachi/sort/insert/remove/concat`, `tostring`, `loadstring`) and the rest
  (the Lua VM).
- **loads**: how many instances were created from the script and the time of their root chunk.
- **per host API call**: calls, total, mean and worst time, split into argument conversion, the binding itself and result
  conversion, and the units that crossed the boundary in each direction (a unit is a value or a list element), so a call that
  is dear per element shows up as time per unit.
- The `.txt` also ends with all scripts together by API call.

## Reading it
`service` minus `api` minus `builtin` is the time in Lua itself. A binding whose time per call is far above what the call
needs (a count, a lookup) is a candidate for a cheaper engine call. The scripts run partitioned over the worker threads, so
the sum over scripts can exceed the wall time of a tick; compare it with the tick trace (`--gc-tick-trace`, perf feed) rather
than adding it to it.

## Cost
Off: one relaxed atomic load per host API call, per built-in call and per service turn. On: two or three clock reads and one
locked per-thread tally update per call; use it for measurement runs, not for play.
