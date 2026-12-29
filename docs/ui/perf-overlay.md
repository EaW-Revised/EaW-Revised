# Performance overlay

A dev tool of the production viewer: FPS, the frame-time graph and the simulation's cost per
tick, drawn over the view. It is not part of FoC's look; clarity comes first. It is presentation only:
it reads wall-clock timers, never a command, a snapshot, the replay or a hash, so a run with it shows
the same tick hashes as a run without it.

## Use

- **Key: F3** toggles it in the tactical views (space or land, live session or not) and in the galactic view
  (`--eawr-galactic`: the galaxy map and the planet views). Modifier chords do not.
- **`--eawr-perf-overlay on|off`** (default `off`) starts a run with it shown, for captures. The key
  still toggles it afterwards.
- It costs nothing while hidden: no timer runs and the font cache is only read the first time it is
  shown.

Why F3: nothing in our own bindings uses it (the tactical camera, the battle input and the HUD), and
the debug build's hotkey survey puts its function-key tools on the main menu only. FoC's retail tactical
keymap has not been checked key by key ("unverified"); the key is one constant
(`EawrPerfOverlay::key_name` and `MapMode::input`) if a clash turns up.

## What it shows

| Row | Meaning |
| --- | --- |
| FPS, frame ms | Frames of the last second; the last frame's wall-clock time. Green at 55 FPS or more. |
| avg, worst / 5 s | The average and the slowest frame of the last five seconds. |
| frame graph | One bar per 1/150 of the last five seconds, each the worst frame in it, so a hitch is a spike. Lines at 16.7 and 33.3 ms; the scale steps up when a frame exceeds it. |
| TICKS/S | Simulation ticks completed per real second, measured: the ticks of the last second over that second. Colour: green within 10% of the rate the speed setting asks for, amber down to 60%, red below. In the galactic view the right side shows the clock in effect, `speed x4.00 = 120/s` (the factor of the displayed snapshot over the 30 Hz base), or `paused`. A speed setting that is not delivered shows here as a measured rate under the asked one; the Sim tick row says whether the tick cost explains it. |
| Sim tick | What the newest tick cost the simulation thread (`step` plus the `fog` copy for the world), its average and worst over five seconds, and a second graph. Lines at 16.7 and 33.3 ms (the 30 Hz tick period). |
| phases | The newest tick's named parts. |
| VERDICT | One line from the diagnostics hub: `ok`, `idle` (paused, loading), `sim-bound: <phase> <ms>`, `render-bound: GPU / render thread / main thread <ms>`, `coupled: ...`, `external: ...` or `unknown`, with the inputs under it (tick p95 against the tick interval, frame p95 with its main / render / GPU split, the session-lock waits of the simulation and of the frame). A hint over the last 5 s, recomputed once a second; never a performance claim. |
| HITCHES | The last three hitches, newest first: `tick 1234: 31.0 ms (median 4.2), command-source +26.0 ms [autosave]` or `frame 880: 41.0 ms (median 8.1), gpu +30.0 ms`: the number, the cost against the running median, the phase (tick) or frame part (viewer, render-thread, gpu, lock-wait) that carries the excess, and the scheduled work within two ticks (autosave, a GC day, an AI step, a pipeline compile). The header counts all hitches so far. |
| PATTERN | When hitches repeat: `sim pattern: every 300 ticks (18/20, tick-locked, phase 0), cadence ..., command-source +14.0 ms, marker gc.ai.perception 18/20` for the simulation (spacing in ticks) and `render pattern: every 40 frames (...)` for the frames (spacing in frames). A pattern that follows wall time instead of ticks is named `wall-locked`. `none yet` until five hitches were seen (fewer cannot show a pattern, and the row never calls them irregular). The render line counts frames and carries no simulation cadence hint. The verdict's main-thread rule prints `engine not measured` (frames carry only the viewer's own main-thread time). |
| draw calls, units | The renderer's draw calls in the last frame, and the units the local player sees. |
| overlay | The overlay's own CPU time per shown frame (recording the samples, plus the draw commands it rebuilds at 20 Hz; the canvas keeps them between rebuilds). |

Bars are green up to 16.7 ms, amber up to 33.3 ms and red above. The panel sits at the top left and its
text scales with the view height (13 px at 720 lines, 39 px at 2160), in the HUD's `EmpireAtWar-Medium`
face from the font cache (the engine font without one).

## Diagnostics hub (legacy EAWR-8058)

The VERDICT, HITCHES and PATTERN rows read one `DiagHub` (`include/eawr/core/perf_diag/hub.hpp`, the viewer's instance in
`apps/viewer/src/diag_hub_host.*`), the viewer's reader of the diagnostics: the simulation thread's `SimFeed`
(per tick, per phase, markers; the hub reads its own ring set, the telemetry writer keeps the other) and the frame side (`FrameDiag`: main thread, render thread and GPU times joined by engine frame
number, plus pipeline-compile markers). The hub drains them once per frame on the main thread, keeps a five second window, and runs
the shared hitch, pattern and verdict analysis (`include/eawr/core/perf_diag/`). The overlay and the report fields
read the hub, never the rings, and none of them takes the session mutex per frame. The telemetry writer (P6) reads the other ring
set and does its own analysis; neither reader takes records from the other.

- **Consumers:** the overlay while it is shown, a run recorded from the command line (`--eawr-frame-diag`, `--eawr-frame-diag-csv`,
  `--eawr-perf-trace`: the report carries the same lines). The telemetry feed alone does not wake the hub.
- **Off costs nothing:** with the overlay hidden and no recorded run the hub is inactive: its ring set is off (not allocated),
  the frame side stays off, `pump` returns at once. One bool test per frame. A session writes a record into each ring set whose
  reader is on and into no other; with both readers off the producer pays one relaxed load.
- **Lifetime:** each session (the battle, the galactic game) attaches its feed while the hub is active and detaches when the
  session ends or the hub goes idle; a mode switch (galactic to battle and back) attaches the other feed and the view follows the
  newest attached session, with fresh windows. A session that ends without detaching is noticed by its feed's liveness token and
  forgotten without touching it.
- **Async AI lane wait:** while the hub reads a galactic session it also asks for that session's fine phases, so the sim thread's wait for
  the async AI lane (`ai_lane_wait`) is measured. A tick that is slow because the sim thread waits for the lane reads
  `sim-bound: waiting on the AI lane N ms per tick` (rule 11) and the inputs line ends with `AI lane wait N ms/tick`; without that
  measurement the wait would look like a starved sim thread. The wording stays: ticks for the simulation, frames for rendering.
- The verdict's frame inputs: the main thread time is the viewer's own work; the render-thread and GPU times arrive two frames late
  and are left out ("-") while they were not measured.

## Tick-cost source

`platform::LiveSession` times each tick on the simulation thread (`LiveTickCost`: a total and named
`LivePhaseCost` parts) and keeps the newest 4096 ticks; `tick_costs_after(tick)` hands them out under the
session's existing lock. `platform::LiveGameSession` (the galactic view) does the same for each parent step, with
the phases `command-source` (the callback that runs the GC AI) and `session-step`. The overlay takes whatever phases a tick carries, so another sim phase timing
(for example the order tick's path-search work) appears by appending a `LivePhaseCost` to the tick it
belongs to; nothing in the overlay names a phase. The timers sit beside `TacticalSession::step`, never
inside it.

Note: the older overlay tick graph still reads `tick_costs_after` under the session mutex (an existing path, unchanged). Only the
VERDICT, HITCHES and PATTERN rows and the report's `diag_hub` field come from the hub, which reads the rings and never takes that
mutex.

## Report

Every map report has a `perf_overlay` object (`shown: false` while it was never shown). When shown it adds
`fps`, `frame_ms`, `frame_ms_avg`, `frame_ms_worst`, `tick_source` (`live_session` or `none`), `ticks`,
`ticks_per_second`, `clock` (`null` outside the galactic view, else `speed_factor`,
`nominal_ticks_per_second` and `paused`), `tick_ms`, `tick_ms_avg`, `tick_ms_worst`, `tick_phases`, `draw_calls`, `visible_units`, `toggles`,
`font`, `font_size`, `viewer_build` (`release`/`debug`, our library), `engine_build` (`editor, debug-enabled`, `debug template, debug-enabled` or `release template`: the Godot binary hosting it), `engine_version`, `engine_hash`, `rect` and `own_cost_ms` (`samples`, `avg`, `max`).
`tests/presentation/renderer/test_live_session.py` checks the key and the older fields on a GPU host (not `viewer_build`, `engine_build`, `engine_version` or `engine_hash`, whose text is covered by `ui_build_label_contracts`);
`tests/ui/perf_stats_tests.cpp` covers the model (`include/eawr/presentation/ui/perf_stats.hpp`). The shown overlay's `diag` object (and
the top-level `diag_hub` object of every map and galactic report, `null` when the hub never ran) carries `verdict`, `inputs`,
`hitches`, `tick_hitches`, `frame_hitches`, `dropped`, `sim_pattern` and `frame_pattern`: the same lines the overlay shows;
`tests/core/perf_diag_hub_tests.cpp` covers the hub.
`tests/presentation/renderer/test_viewer_galactic_command_bar_runtime.py` runs the live galaxy at 1x and with
fast forward and prints the measured TICKS/S and tick cost (an observation, not a gate); the gate is the schedule
arithmetic on injected time in `tests/galactic/live_game_session_tests.cpp`, and `tests/ui/perf_stats_tests.cpp`
covers the rate arithmetic.

## Fast forward and the live pacer

The galactic live pacer (`LiveGameSession`, ADR-013) runs one parent step per interval of
`1 / (30 x speed)` s on a fixed-rate schedule (`LivePaceSchedule`): step n after a rebase is due at
`start + n x interval`, so wake-up latency and the step's own cost do not add to every period. A resume,
pause or speed change starts a fresh schedule; a backlog beyond `max_catch_up` (5, the tactical pacer's value)
is dropped, so a world whose ticks cost more than the interval is bound by its tick cost and never spirals.
The factor itself is data: WGM-210 (4x), `galactic::fast_forward_factor_raw`.

## Network section (legacy EAWR-4043)

The network line also shows sealed lead ticks and input delay in milliseconds at the agreed match speed
(four ticks are 133 ms at 1x and 67 ms at 2x).
Per-seat tick time is observed input-frontier cadence, including stalls and packet batching; it is not remote CPU cost.
The `recv avg/max` figures measure local native-ready-to-consume age for accepted sealed batches when the transport
provides receipt timestamps. GNS timestamps refer to the native message that made an ordered application frame ready,
including a completing fragment or redundancy delivery. They do not measure the age of its first wire byte.

Wait counters use `B` for a missing peer batch, `Q` for a missing batch with decoded frames still queued for consumption,
`H` for a hash exchange, `T` for an agreed timing activation awaiting votes, and `O` for another admission barrier.
`Q` diagnoses consumer backlog; it does not assert that the particular missing tick is present in that backlog.
The summary log spells these out as `wait_batch_s`, `wait_queued_s`, `wait_hash_s`, `wait_timing_s`, `wait_other_s`
and corresponding `_ms` fields. Cause changes partition waiting time without resetting the longest overall stall.
Poll gaps and receipt age use one-second observation windows. Unknown receipt age remains unmeasured.

In an online or LAN match the panel gains a network section: a one-line verdict, the lockstep waits (waits per
second, milliseconds waited in the last second, the longest wait in the last 10 s), the seat the simulation waits
for right now, and per remote seat the round trip, jitter and packet loss (`rtt -` until the transport has a
sample; loss is 0 where the transport cannot tell) and a `route` row naming how that link is carried: `direct`, `relay` or `unknown` (not open yet, or a plain LAN stream).
A relayed link shows as `relay (own)` or `relay (cloudflare)` (plain `relay` when the transport cannot name the provider).
When the transport flags a relayed link as lossy for a while (receive loss at or above 15 % for 20 s, cleared below 5 % for
10 s) the section adds a hint row, `Network route degraded (relay own, 22% loss)`, and the net log gets a `route-degraded` /
`route-recovered` line with the loss; the summary line marks that peer `degraded`. Observation only: nothing switches the
route. The skirmish match and the co-op campaign share the row, the hint and the log lines.
The co-op campaign driver (galaxy and its retained child battles) feeds the same section, and logs `stall-start` and
`stall-end` lines with the waiting peer and duration, plus one `route` line per peer when its route becomes known. Every wait counts, however short: the `stall-start` log line
only fires after a second. The verdict reads `network: waiting on peer 1 640 ms` when waits add up to 100 ms or
more in the last second (or one runs that long now), `peer slow: peer 1 at 300 ms per tick` when that player's PC and not the
link explains the wait (legacy EAWR-7528), `game: frame 48 ms, sim 31 ms` when the frame or tick average
is over one 30 Hz tick, otherwise `ok`. "peer slow" (`verdict=peer-slow` in the log) needs all of: most of the wait is a missing input batch,
the link is measured and steady (jitter at most 20 ms, loss at most 1 %, route not degraded), and the peer's input tick is at least
twice what the match speed, our own tick cost and the link's one-way time over the input delay can explain. These limits are ours,
picked from one owner log (peer ticks of 68 to 504 ms at RTT 85 to 94 ms). Any other wait reads "network", also one for a peer
whose inputs stopped altogether.

For tactical LAN and online matches, start the viewer with `--eawr-perf-trace <csv>` to also write
`EAWR net event=desync-encode` to godot.log on each completed world tick used for a desync check.
`tick` is the world tick, `state_bytes` is the size of its canonical world encoding before network controls,
and `encode_ms` adds the trace's canonical worker barrier and serial encoding phases, excluding hashing.
The check reuses the bytes and timings from the step. Setup and paused control ticks have no stepped world
encoding to report. This line is off by default. The overlay alone and the cadence-only
`--eawr-sim-cadence-profile` mode leave it off.

While a match runs, godot.log gets one line every 5 s whether or not the overlay is shown:
`EAWR net summary seat=0 verdict=ok wait_peer=- wait_ms=0 stalls_per_s=0 stalled_ms_1s=0 longest_ms_10s=0 frame_ms=8.0 sim_ms=5.0 peers=1:route=direct,rtt_ms=80,jitter_ms=5,loss_pct=0.0`.
Map reports carry the latest numbers as a `net_perf` object (the last match's numbers; `null` if no match ran). The model is
`include/eawr/presentation/ui/net_perf.hpp`, covered by `tests/ui/net_perf_tests.cpp`. Presentation only: it never
touches lockstep, the simulation or any hash.

The panel shows two rows, "viewer: release" and "engine: 4.7.2 editor, debug-enabled", and a third with the engine signature. The window title says the same, e.g. "EAWR Viewer (viewer: release; engine: Godot 4.7.2 editor, debug-enabled, eawr 5b733a90f)"; with a launcher mod profile it reads "EAWR Viewer - <profile> (viewer: ...)". An engine with debug support is slower and says so in these rows, not in the window title: the viewer writes the title through the display server at startup and again after every engine title update, so the engine's own " (DEBUG)" suffix never shows.
The signature comes from the startup engine guard (`current_engine_signature()`, `docs/engine-guard.md`): "eawr <9-character hash>" for our patched engine, or "UNPATCHED ENGINE (<build>)" / "UNPATCHED ENGINE (unverified)" (red on the overlay, spelled out in the title) when the build or hash does not match the pin or the launcher passed `--eawr-engine-unverified`. The report adds `engine_signature` and `engine_patched`. The viewer only displays this; the rule lives in `include/eawr/presentation/engine_signature.hpp`.

## Degradation line (legacy EAWR-6846)

When the session has degraded something (docs/degradation-ledger.md), the panel shows one extra row above the render counts:
`degraded 12 in 3 classes` (distinct objects, then (code, source) classes), with `, 2 unknown` appended when some items have no
source. No row while nothing is degraded. The line is `core::degradation::overlay_line`; the caller refreshes it with
`set_degradation` at most once a second (the galactic view does), so the overlay only shows a string and takes no lock itself.
The line is observation only: the same distinct-object count the summary file carries, never an input of the session.
