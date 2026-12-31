# Tactical time controls: pause and game speed

## Applicability

- Product: Star Wars Empire at War: Forces of Corruption, a tactical battle in skirmish or single
  player. The claims come from the FoC debug build, read on 2026-09-28 under the
  [clean-room rule](../clean-room.md); the private evidence map (IDs TE-01 to TE-12, with the (legacy EAWR-617) flash/final-pose reread) is under
  the ignored `out/research/`. Data claims name the file. Pause and speed controls, gap 10 of the Phase 2 plan.
- Bounded question: what the time panel's pause and fast-forward buttons and the game-speed
  setting do, which keys drive them, and what still works while the battle is paused.
- Source tags: **research** (debug build), **data** (a FoC file), **project** (a remake choice)
  and **unverified** (not established; the remake takes the least visible behaviour).
- Related: the logical rate and the speed steps in [tactical tick rate](tactical-tick-rate.md)
  (TR-01, TR-02); the HUD art in [ui-layer](../ui/ui-layer.md) section 1.3.

## Interface

- Input: presses of the time panel's two buttons (`b_play_pause_t`, `b_fast_forward_t`), the
  tactical speed setting (a profile option, five steps), and the game mode (skirmish or single
  player against network multiplayer).
- Output: how many logical frames run per wall-clock second, or none while paused. One logical
  frame is always 1/30 s of game time (TR-01): nothing here changes what a tick does.
- Retained state in single player: the time state (play, paused or fast forward) and the speed setting. Neither
  is simulation state; neither enters a command, a replay or a state hash. Multiplayer uses the agreed project controls below.

## Rules

| Rule | Behaviour | Source |
|---|---|---|
| TM-01 | The tactical speed setting has five steps, 0 to 4, default 2. A step selects a target of 10, 20, 30, 45 or 60 logical frames per wall-clock second. | research TE-01, TE-02 (TR-02) |
| TM-02 | The game waits at least `1000 / target` whole milliseconds (integer division) between two logical frames, so the steps run at most 10, 20, 30.3, 45.5 and 62.5 frames a second. | research TE-03 |
| TM-03 | Fast forward replaces the target with 120 frames a second (an 8 ms wait, at most 125 frames a second) while it is on. A playing cinematic forces 30. | research TE-03 |
| TM-04 | The time state is play, paused or fast forward. It starts at play. Pause and fast forward refuse to work in network multiplayer (LAN, internet, Steam); in skirmish and single player they work. | research TE-04, TE-05 |
| TM-05 | The pause button is a toggle (`Toggle` yes in `CommandBarComponents.xml`; tooltip "Pause/Play the game"). Selecting it pauses; deselecting it plays. Pausing from fast forward ends fast forward first. Playing from paused returns to play at the speed setting, never to fast forward. | research TE-04, TE-06; data |
| TM-06 | The fast-forward button is a toggle too (tooltip "Click to toggle accelerated game time"). It acts on the mouse press, not the release. It turns fast forward on only from play, and off again from fast forward; while paused it does nothing. | research TE-05, TE-07; data |
| TM-07 | Paused means no logical frame runs: the frame counter holds, so every unit, projectile, timer and the victory countdown stop. The display, the camera and the interface keep running. | research TE-08 |
| TM-08 | While paused the pause button flashes, and the fast-forward button is disabled and tinted grey (128, 128, 128). Playing stops the flash, enables the fast-forward button and takes the tint away. | research TE-04 |
| TM-09 | Pausing shows the pause banner: the `pause_shell` shell (`i_attack_mode.alo`) with the text `TEXT_GAME_PAUSED` ("Game Paused") in `Battle_Pending_Message_Color` (255, 32, 32, 240, `GameConstants.xml`) and a button reading `TEXT_BUTTON_RESUME_GAME` ("Resume Game") that plays again. Both lines are text buttons drawn with the bold request (GHUD-S66: a lighter face is drawn twice, one pixel apart). In a tactical battle the banner's show animation jumps to its end. Playing hides it. | research TE-04, TE-09; data |
| TM-10 | Movement and combat orders given while paused wait for the next running frame. Selling a structure is refused while paused. See TM-10a for production and reinforcement. | research TE-10, FS-02 |
| TM-10a | Outside network multiplayer, the tactical buy and cancel buttons send during pause. The command service runs outside the frame gate (FS-02). Units, research and station upgrades join their queues immediately. Cancellation removes the chosen entry and refunds its paid amount in the same call. Removing the front starts the next entry's full timer, which stays frozen until play resumes (WPR-30/31). Reinforcement call-ins also execute immediately. The tray click builds the reinforce event and the event service runs it outside the logical-frame gate (WBF-12); the event's execution has no pause test and, in a space battle, performs the space reinforcement in that same call, which creates the team and squadron objects, charges the population and takes the unit out of the pool. The ships appear, the population counter rises and the red fog grid clears around them while the banner stays "Game Paused"; nothing moves (the objects stand at their hyperspace-arrival start until frames run). | debug build read of the tactical buttons, command and queue removal (2026-12-29), owner-confirmed retail clips `drop_on_FOW.mp4` and `drop_on_FOW1.mp4` (2026-12-14, `out/bf/10201-retailclip/result.md`); debug build read of the call-in event and the space reinforcement (`out/bf/10201/result.md`) |
| TM-11 | While paused the tactical camera's smoothed distance, field of view, height and spline position jump straight to their targets instead of easing towards them. | research TE-11 |
| TM-12 | No key drives pause, play or fast forward: the default key map has no time command, and only the two buttons (and restoring a saved game) call them. The Escape menu has a pause of its own (the in-game menu, battle dialogs). | research TE-12 |
| TM-13 | Pausing also pauses movies, positional and looping sound, speech and weather audio; playing resumes them. | research TE-04 |
| TM-14 | Button hover art is an additional quad only when a rollover texture is present. An absent or empty `Mouse_Over_Texture_Name` adds no hover quad; existing base art and text remain. The Resume component `attack_button` in effective `CommandBarComponents.xml` names `i_attack_mode_rollover.tga`; the loader exposes state texture names as token lists and the viewer uses the first entry. The quad is additive unless the component authors `Swap_Texture` (GCF-01), for Resume Game as for the battle prompt's buttons. | debug build reread of button and text-button drawing, 2026-10-10; effective XML and component field table |

### Project choices

| Rule | Choice |
|---|---|
| TP-01 | The simulation has no wall clock (TR-06). The live session's host paces it: in real time, the thread steps one tick per TM-02 interval of the current target and holds while paused. Changing the target or pausing restarts the pacing clock at the current tick, so no tick is made up or skipped. |
| TP-02 | The time state and the speed setting are presentation state. They never enter a command, the replay or a hash, so a run with pauses and speed changes has the hashes of the same commands at the same ticks without them (`tactical_live_session_contracts`, pause and speed case). |
| TP-03 | UI-07 keeps the open tick fixed during pause. Orders wait for the next tick except for the solo space commands in TP-03a/b. Land battles, network matches, seat-controlled sessions (TP-MP04), AI and debug commands keep their tick paths. |
| TP-03a | In a solo space skirmish the simulation thread polls purchases, cancels and call-ins in issue order. Each uses `execute_economy` against the committed world. A successful purchase gets a real queue identity and charges the usual price (PU-15). Cancellation refunds immediately (PU-17). Both publish the ledger and cues and retire the pending preview. A call-in takes the pool entry, charges population and creates the objects with their bonuses and lifecycle gates. The same tick's snapshot is replaced without advancing time, movement, production or income. The frame keeps its previous snapshot and publication time. Arrival starts at frame 0, reaching 1 on the first resumed tick. A story script that reads creation, a planetary weapon or a static missile shield can delay a call-in until the next tick. A purchase or cancellation creates no object. The recording lists executed keys in `PAUS` (tag 25). Viewer playback, headless replay and restore run them in key order before the commands of that tick. Untimed economy orders and scheduler input share an issue sequence. A deferral keeps that position across polls and on resume. A lower player key arriving after a higher one waits for the tick because call-ins share entity allocation and placement. Admission errors release the preview immediately. A recording ending in the pause ends one tick after the completed tick. |
| TP-03b | TP-03a in a campaign battle of a solo game ((legacy EAWR-10201), stage d): the battle is hosted by the galactic session, whose simulation thread is parked while the player has paused it. It polls the viewer's scheduler every 16 ms while parked and gives each queued reinforcement call-in to `GameSession::service_paused_battle`: the command is a `TacticalLayerCommand` with the `paused` flag (bit 8 of its wire opcode, docs/galactic-replay-format.md), keyed to the session tick that has not run, admitted like any command, run in the child's paused frame and recorded as executed. The recording ends one tick after it; a replay or a recording restore runs it first in its tick, before that tick's other commands. A save keeps the battle with the call-in already made (the child log carries it in the `PAUS` extension); a call-in the paused frame cannot take is handed back to the scheduler and runs with the next tick. |
| TP-04 | Each change is recorded in a time track: the tick the next step would run and the new state and target. The live session report lists it (`live_session.time`), and `--eawr-live-replay-out <file>` writes it beside the replay as `<file>.time.csv` (`tick,state,ticks_per_second`). The replay file itself is unchanged. |
| TP-05 | `--eawr-live-speed 0..4` sets the tactical speed setting (default 2), since the remake has no profile options page. |
| TP-06 | A driven capture run advances its presentation tick by `--eawr-live-step` times target / 30 per frame, and not at all while paused, so a scripted pause or fast forward shows the same ticks on every host. |
| TP-07 | The mounted pause shell is held at the final `IDLE_00` pose at the top centre, with the text at its authored bone and Resume Game in its authored button mesh. As in the original, the banner carries no Quit Game button (TM-09); a battle is quit from the Escape menu (MNU-19), which records the intentional departure (WBF-43/48). Missing shell/clip data retains the diagnostic text fallback. |
| TP-08 | Unverified pacing choice: when a live session falls more than 5 steps behind its schedule (`max_catch_up`, the same value for the battle and the galaxy), it drops the missed wall time and goes on from now, instead of running every missed step. What the original does with a backlog, and whether it has a limit, was not established. It changes only how fast the clock on the wall is followed, never what a tick does (TP-02). |

## Cases

| Case | Input | Expected |
|---|---|---|
| TMC-01 | Speed setting 2, play | 30 ticks per nominal second; at most 30.3 a wall-clock second (TM-01, TM-02) |
| TMC-02 | Fast forward pressed in play | Target 120; pressed again: back to the speed setting (TM-03, TM-06) |
| TMC-03 | Paused, fast forward pressed | Nothing happens; the button is disabled (TM-06, TM-08) |
| TMC-04 | Fast forward, then pause pressed | Paused, fast forward off; play returns to the speed setting (TM-05) |
| TMC-05 | Paused at tick N, a move given, play | The order runs at tick N (the next tick) (TM-10, TP-03) |
| TMC-06 | A run paused and fast-forwarded against a plain run with the same commands at the same ticks | Equal per-tick hashes (TP-02) |
| TMC-07 | Paused at tick N, a pooled ship dropped from the tray | At once: the ship exists (arrival frame 0, hidden from the enemy), the population counts it, the pool is empty, the completed tick is still N; no unit moves; the replay of the recording has the same hashes at every tick (TM-10a, TP-03a) |
| TMC-08 | In solo space skirmish, pause at N, buy a unit, research or station level, then cancel its displayed identity. Mix purchases and cancels with a pooled call-in. | A real queue entry and debit appear immediately. Cancel restores the paid credits once. The next front gets its full time. An unaffordable purchase changes nothing. Tick N holds. Replay and mid-pause restore agree on 1/2/4/8 workers (TP-03a). |

## Unknowns

| ID | Unknown | Effect |
|---|---|---|
| TM-U1 | Resolved by the (legacy EAWR-617) debug reread and (legacy EAWR-514) bright/dim captures: an additive `Flash_Texture_Name` quad, falling back to selected art, fades from full brightness to zero every 0.5 seconds on UI time while the base button keeps its normal/hover state. | Implemented by the presentation clock; play removes the flash. |
| TM-U2 | Resolved by the (legacy EAWR-617) debug reread, mounted `i_attack_mode_idle_00.ala` and (legacy EAWR-514) stills: tactical pause holds the final clip pose. | Native frame, text bone, button bounds, rollover art and 7-point component fonts are drawn. |
| TM-U3 | Whether a paused frame freezes the particle and animation clocks as well as the simulation. | The remake freezes everything the presented tick drives (effects, death clips) with the simulation. |

## Fidelity list

- TM-U1/TM-U2 are resolved by (legacy EAWR-617); lit remake captures are compared beside (legacy EAWR-514) retail stills.
- Audio pause and resume (TM-13) waits for the battle audio (battle audio foundation).
- The camera's smoothing snap while paused (TM-11): the remake's camera keeps easing its distance
  while paused.
- Multiplayer pause deliberately extends TM-04 as described by TP-MP01..04 below; the 4x fast forward remains
  unavailable in multiplayer, where the fast-forward button requests the shared 2x instead (TP-MP06).
- In a LAN match the galactic clock bar's authored pause button drives the shared clock (TP-MP02) while the match
  is running and no battle child holds the clock. Its fast-forward button requests the shared 2x and back to 1x
  (TP-MP06). The bar is the only galactic clock control: the developer Pause / Resume, 0.5x, 1x and 2x buttons and
  their Ctrl+1/2/3 keys are gone. The pause button's tooltip carries the shared-clock debounce; the fast-forward
  button's tooltip carries the speed budget and says that 2x is a request.

## Galactic fast forward

The galactic clock's fast-forward button (`b_fast_forward`) is enabled in live campaigns and sends the
strategic speed command with factor 4 (TM-03's 120 ticks a second over the nominal 30), and back to 1 on
the next press. The galactic gate is the same flag as the tactical one (WGM-210), so there is one named
constant. Only ticks per wall-clock second change: tick counts, AI periods in ticks, saves, state hashes
and replays are unchanged.

The factor is applied by the live pacer's wall-clock schedule (`LivePaceSchedule`, docs/ui/perf-overlay.md,
"Fast forward and the live pacer"), and the F3 overlay's TICKS/S row shows the rate actually delivered. A world
whose ticks cost more than the 8.3 ms interval is bound by its tick cost: the pacer then runs ticks back to back
and drops the missed wall time beyond five overdue ticks instead of spiralling.

- Paused, the button is disabled and its press does nothing (TM-06, TMC-03). In single player, pausing from fast
  forward returns the strategic speed to 1 first, so play resumes at normal speed (TM-05, TMC-04); in a LAN match
  the shared speed survives the pause (TP-MP06).
- In a LAN match the 4x factor is never sent: the button requests the shared 2x instead, even with one human left
  (TP-MP06). One request is in flight per seat: a second press for 2x waits until the agreed state answers, so a double
  click cannot spend the speed budget. A press on the lit button (the agreed or requested 2x) always asks for 1x at
  once, also while the seat's own 2x request is still in flight: the 1x request replaces it and is never held behind it, and the speed budget never refuses or counts a
  change back to 1x (owner online test 2026-11-17). With more than one active human seat the sim refuses any strategic or battle (tactical)
  factor above 2x from any seat (`not_authorized`), so a
  hand-made command cannot bypass the button. Speeds up to 2x are not refused in multiplayer. A rejoin that makes
  the session multi-human lowers a faster strategic speed to 2x in the same canonical step.


## Multiplayer pause: owner-requested project extension

Retail MP-33 and TM-04 remain evidence of network pause refusal. The owner requested a working pause in
multiplayer skirmish and Galactic Conquest on 2026-10-21. These project rules intentionally extend that behaviour.

| Rule | Project behaviour |
|---|---|
| TP-MP01 | Explicit pause/resume is a canonical sealed human-seat input at an agreed session boundary. Session ticks continue; actual tactical world ticks and galactic frames stop. Rendering, camera/input, transport polling, keepalives, relay renewal, hash votes and real loss detection continue. No pause flag disables NET-1507 or peer-loss deadlines. Resume rebases pacing, without making up frozen world time. |
| TP-MP02 | One boolean player hold is shared by all active humans; AI, script, spectator and departed seats cannot request it. Redundant pause preserves the original actor. Any active human may resume once, without a quota. GC single-player nesting is unchanged, and a child/summary-owned galaxy hold survives player resume. During a GC child the tactical hold affects that child; the galaxy is already frozen. A disconnected actor's hold remains until another active human resumes; the last human's agreed departure clears the obsolete player hold for AI continuation. |
| TP-MP03 | Pause has no budget in any mode, skirmish and Galactic Conquest alike, by owner decision (legacy EAWR-4574): a pause is refused only inside a one-session-second (30-tick) debounce after the same seat's previous pause or resume, against double clicks. Resume is never refused, and redundant pause is a no-op that costs nothing. The debounce counts session ticks, so it runs while world time is frozen; a network admission stall does not advance it. The authoritative limiter runs in canonical execution order and is hashed/reconstructed with the player hold. This is an owner-decided deviation: the debug build refuses network pause altogether (MP-33, TM-04), and its only multiplayer clock throttle is the local speed throttle of MP-06. Shared speed changes have their own budget (TP-MP06). |
| TP-MP04 | Tactical orders admitted during pause wait in canonical order for the next actual world tick, and acquire that world tick when installed. The named `eawr-match-pause-v1` sealed input and `eawr-match-session-replay-v1` journal preserve control-only session boundaries, actor, refused attempts, queued orders and world-tick mapping. The ordinary tactical replay records world commands; its `.session` companion is saved beside it by CLI output and Save Replay. Playback/recovery through the adapter reconstructs the session without wall waits. Missing/older journal versions are explicitly refused; the world replay alone remains a world-only recording. Journal size is bounded to 64 MiB and an exhausted recording is reported as unavailable. |
| TP-MP05 | The existing tactical pause shell shows persistent `Paused by <display name>` and Resume Game. The GC galaxy has the same persistent actor notice. The caption changes only from agreed state; pending requests have feedback. Recovery/loading/desync notices take precedence. Quit remains available. Fast forward is not enabled by this change. |
| TP-MP06 | Shared speed (legacy EAWR-5355). Debug build, read 2026-11-07 (MP-06, MP-33, TM-01/04): in multiplayer any player may change the shared speed through the options sliders; there is no host or seat check, only a local throttle of fewer than 2 changes in the last 45000 ms. The options event applies both settings (0 to 4, so at most 60 frames a second = 2x) at its execution frame on every peer, and in multiplayer posts "<issuer name>: <game speed changed text>" in the issuer's colour, with the chat sound when the issuer is another player. The 4x fast-forward button does nothing in multiplayer. Pause and resume only flip the paused state, so the speed setting survives a pause. Project behaviour: in a LAN Galactic Conquest match the clock bar's fast-forward button sends the agreed `SetSpeed` 2x and, pressed again, 1x. Any active human may, within a budget of 2 speed changes per 10 session seconds per seat, counted at the sealed executing tick, where a change back to 1x is never refused and not counted (owner online test 2026-11-17); this window is an owner decision (2026-11-07) and deliberately deviates from the debug build's 2 changes per 45 seconds. The sim refuses a strategic factor above 2x while several humans are active. The speed survives an agreed pause. Every seat shows "<name> set the galactic speed to 2x". Lockstep runs at the slowest seat and never skips a tick (MP-31), so 2x is a request: while the shared speed is not 1x the notice line names the requested factor and, when the measured agreed tick rate is below 95% of it, "running at N.Nx: the slowest player's computer sets the pace". Pacing only (TP-02): the speed sits in the snapshot clock and saves as before and changes no state hash; no new command, wire or save format. In a LAN Galactic Conquest battle (the retained child battle with the agreed clock) the battle's fast-forward button works the same way on the tactical speed: a press requests the shared 60 ticks a second and, pressed again, the nominal 30, through the agreed tactical `SetSpeed`, never the local 120 of TM-03; one request is in flight per seat, the button shows the agreed (or requested) 2x, and it is disabled while the battle is paused. The sim refuses a tactical factor above 2x while several humans are active, and a rejoin that makes the session multi-human lowers both speeds to 2x. In a skirmish LAN or online battle the fast-forward button requests the shared speed step 4 (60 ticks a second) and, pressed again, the default step 2 (30), through the agreed options input that the = / - keys already use; one request is in flight per seat, the local 2-per-10-second window applies to every step except the return to the default step 2, which it always accepts and does not count (owner online test 2026-11-17: the seat that asked for 2x could not end it within the window), a return to step 2 that synchronization refuses at submission waits for the next submission instead of being dropped, and the button is disabled while the shared pause holds. In every multiplayer battle the HUD names who changed the shared speed ("<name> set the battle speed to 2x", five presentation seconds; presentation state only, outside the hashes) and, while the agreed rate is not 30, shows "Battle speed 2x" or "Battle speed 2x requested, running at N.Nx: the slowest player's computer sets the pace" from the measured agreed tick rate. A peer restored by resync or rejoin replays every agreed options input while it catches up, so it paces at the shared speed and its HUD shows it. |
| TP-MP07 | Galactic speed from Options (legacy EAWR-9031). The Options "galactic game speed" slider is the same five steps as the tactical one (0..4, default 2 = 1x; setting `gameplay.strategic_speed`). A step becomes the galactic clock factor `speed_step_rates[step] / 30` = 1/3, 2/3, 1, 3/2, 2 and is sent as the ordinary strategic `SetSpeed` order (`LiveGameSession::set_galactic_speed_step`), so a single-player game and a multiplayer game use one path: in multiplayer the order is agreed and applied on every peer at the same tick, any active human seat may change it (retail has no host check, TP-MP06; last agreed order wins), the sim refuses more than 2x with several humans and the clock limiter budget applies (a change back to 1x is free). A new game applies the saved step once at its start (single player: the local setting; multiplayer: the host's setting only); a restored save or a resumed saved room keeps the speed it was saved at (the clock is part of the checkpoint); a setting outside 0..4 changes nothing (a stored one loads as the default step). Accepting a changed step in the in-game Options of a running galactic game sends it at once as the same order, through the clock bar's path (in multiplayer under the clock bar's guard). **Sourced, not data:** the galactic mode takes its target frames a second from the same five-entry lookup (10, 20, 30, 45, 60) by the strategic index 0..4, and an out-of-range index leaves the setting unchanged (walk WGM-119, debug build); the step targets over the nominal 30 give the factors above. No data sets the table: GameConstants and all effective XML were searched (2026-11-30; speed, game speed, strategic speed, galactic speed, speed setting or step, target fps, time compression, clock speed and frame rate, with and without underscores, any case) and only `Object_Max_Speed_Multiplier_Galactic` exists, an object movement multiplier that is not the clock. Like the tactical clock (TM-02), the project runs the exact factors, not the integer-millisecond waits. Pacing only: no new command, wire or save format. Evidence: debug build WGM-119, MP-06, TM-01; project decision (legacy EAWR-9031). |

The two/three-peer production-adapter contracts cover equal session digests, a ten-minute hold with frozen world
state, queued orders, another human's resume, replay reconstruction while paused and after resume, quota edges,
and true link loss while paused on 1/2/4/8 workers. The watchdog contract models ten minutes of healthy reliable
traffic followed by real silence. The GC contract covers concurrent human pauses and a retained child; the GPU
case checks the actor caption and the authored Resume control.
