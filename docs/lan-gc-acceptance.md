# Two-host Galactic Conquest acceptance

The GC case of `tools/rig/Invoke-LanAcceptance.ps1` stages the same viewer
artifact on two remote GPU hosts and uses their normal rig queues and private
desktops. Supply the current agent hold file; an unknown reservation state is
an error. The source and artifact commits must match.

Use `-Case galactic -Ticks 9000 -DryRun -TimeoutSeconds 1800` for the short
rehearsal, then `-Case galactic -Ticks 81000 -TimeoutSeconds 7200` for acceptance.
Both commands also require `-HostMachine`, `-JoinMachine`, `-HoldFile`,
`-ViewerArtifact`, and preferably `-OutRoot`. `-Campaign auto` chooses the first
hostable entry in the installed campaign list (one with a playable faction); a named
campaign must occur in that list.
The backend list also contains single-player-rule campaigns. This automation bypasses
the lobby UI, so it cannot verify the Co-op tab; its opposing-human and human-battle
coverage requirements cannot be met by a co-op run.
No mod root is mounted for this stock-content qualification.

Both human seats occupy opposing factions. Unheld factions retain their agreed
AI controllers. Each local script submits ordinary pause, resume, speed and
fleet movement commands through the lockstep session. Movement follows the
installed campaign's graph towards an opposing human planet. Battle choices
and result acknowledgements use ordinary seat commands. In a child battle each
peer sends attack/approach orders for its own units through the retained tactical
feed, using its published seat binding and snapshots. No conflict or force
is injected. If the selected campaign or its ordinary orders do not produce
the required battle or auto-resolve, the run fails coverage.

Playable MP AI factions run the entry's `AI_Player_Control` type for them (else their
authored `Basic_AI`) using the one globally agreed difficulty, turned into a level
and looked up in that player's own XML difficulty mappings (GCMP-AI-01..04 in
[campaign setup](behaviour/campaign-setup.md#multiplayer-ai-project-policy)). This
is project policy, **not retail parity**: the private evidence receipt
`out/mp4481/retail-rule.md` distinguishes retail's authored campaign-pair path
from this shared-seat extension. Ambient controller absence is preserved;
unsupported playable controller inputs refuse before agreement. Per-seat AI
difficulty is a possible follow-up and is not present in the current agreement.

The host sets the room's one AI difficulty for every AI faction (`-Difficulty easy|normal|hard`, default the room's
Normal). Each peer's `gc.json` reports the agreed difficulty entry and the level it stands for, and the verifier requires
both peers to report the same value, the level the host asked for.

Each seat restores 1× and requests 2× after its pause/resume and the 45-second
LAN clock admission window. Movement starts after these clock exercises, so
both speed changes target the strategic clock. Both the stamped requests
and the published clock-change events must agree; selecting an unchanged 1×
speed cannot satisfy the shared-clock gate.

`Ticks` measures simulation ticks at 30 ticks per second, including strategic
and child play and excluding player pauses. The setup offer fixes its final
session tick at `Ticks + 3000`, allowing for pauses and transitions. Both peers
must finish the existing final-hash agreement before the viewer exits. The
extra allowance is not credited as gameplay unless the owner clocks advanced.
A rehearsal can report `DRY_RUN_PASS`, never an acceptance `PASS`.

Each peer exports `hashes.csv`, `costs.csv`, `trace.csv`, `gc.json`,
`match.eawr-replay`, a viewer report and a process receipt. The verifier requires
complete identical hash rows, equal nonempty replay bytes, a returned human
space battle, auto-resolve, movement by each seat, shared clock commands,
installed native AI activity, an agreed end and clean task cleanup. Missing
evidence or a network/checkpoint diagnostic fails the run.

Costs are wall milliseconds around the successful lockstep pump: simulation,
hash/monitor work and transport polling for that completed tick, excluding
the recorder's file writes. Wait-only pumps have no cost row. Stalls count
transitions into a completeness wait while a simulation tick is due. Latency
uses originating monotonic timestamps locally and measured clock-offset bounds
across hosts, without subtracting the configured delay.
Inputs stamped from `barrier_tick - input_delay` through `barrier_tick` that
execute on neither peer are reported as `unexecuted_tail_orders`, with a
separate count, and excluded from latency statistics. This allowance requires
equal agreed barriers and matching configured delays, and is capped at 64
orders per originating peer. Earlier missing executions, one-sided executions,
or an exceeded cap fail verification. Tail orders cannot satisfy movement or
latency coverage.

The launcher enables `--eawr-lan-acceptance` together with
`--eawr-gc-lan-acceptance <campaign>`, `--eawr-gc-lan-out <directory>` and
`--eawr-gc-lan-final-tick <tick>`. Partial GC argument sets are refused. The
qualification recorder and script exist only with this explicit opt-in.
Their counters are not world state and do not enter hashes
or replay bytes. Ordinary launches retain the default session cap and driver.
The GC acceptance lobby logs its transport phase, seat readiness, identity and
start/refusal reasons every five seconds, plus its ordinary LAN diagnostics.
Ready and Start automation each makes at most three attempts per lobby revision,
at least five seconds apart; a new revision restores its budget immediately.
Paired queue acquisition yields partial leases on a queue deadline and retries
within the overall deadline. Transport and configuration exceptions fail after
partial leases are released.
`--eawr-gc-lan-peers <N>` (2 to 8, default 2) sets how many human peers the scripted lobby waits for: every peer readies
its own seat once N seats are in the room, and the host starts when the room enables Start. No peer id is assumed (a
peer's id follows its connection order). The one-host N-viewer case
(`tests/presentation/renderer/test_viewer_galactic_3viewer_lan_runtime.py`) runs a host and two joiners on one GPU host;
the room's rule of at most two human sides makes the three humans a 2 + 1 split, and
`tools/rig/lan_gc_acceptance.verify_viewers` checks that every peer reaches the agreed final tick, none desyncs, the
hash streams and final state hash are equal and the claimed seats are the roster's human seats.

If setup cannot launch within 300 seconds, it writes a failing lobby
`report.json` and exits with status 3; this cannot earn gameplay credit.

## Reloading a saved campaign (`--eawr-gc-lan-load`)

`--eawr-gc-lan-load <saved .eawrsave>` (host only, with the GC acceptance options above) makes the scripted host reload a saved
multiplayer campaign instead of starting a new one. Once `--eawr-gc-lan-peers` seats are in the room, the host takes the same
steps as the lobby screen's Load Game and Apply Saved Seats: it reads and inspects the save, seats each player in the room on a
saved human seat in saved order, applies the save's faction rows to the room, restores the save and sends it to the guests. The
restore, the transfer, the agreement and the launch are the product's own (`GalacticLobbyBackend`). Every saved human seat that no
player of the room holds leaves at the load barrier and the computer plays its faction (a deliberate deviation from retail,
`docs/behaviour/deviations.md` DEV-35). The save must have been made by the same build; the run then starts through the room's
own Start and plays under the usual acceptance scripts until the final tick. A save that needs a joining player (more players
than saved humans) is refused, because the scripted peers do not join factions.

Two viewers loading a 3-human save is the vacant-seat case. The rig test
`tests/presentation/renderer/test_galactic_reload_acceptance_runtime.py` runs it with a private save named by
`EAWR_JOB_RELOAD_SAVE` (never committed) and keeps a picture of the running game.

## `--eawr-lan-lobby` and the acceptance mode

The standalone `--eawr-lan-lobby` mode (`apps/viewer/src/lan_lobby_mode.cpp`) shows the lobby screens and runs scripted steps in
them, but it has no launch: its report only records `started`, and nothing hands a started room to a game. A Start there ends at
"The campaign room is frozen for Start; the galactic game driver finishes the launch" (legacy EAWR-9091). It is for lobby pictures and lobby
behaviour (staging rows, Apply Saved Seats, the restore and its agreement), not for launching. To launch a game on the rig use the
acceptance mode of this page (`--eawr-lan-acceptance --eawr-gc-lan-acceptance`), or the full front end by hand.

## Rejoin of a dropped player (`tools/rig/Invoke-LanRejoinAcceptance.ps1`)

Three real viewers play one Galactic Conquest LAN game on two GPU hosts under their normal paired rig lease: the room host and the
first joiner on `-HostMachine`, the third viewer on `-JoinMachine` (a real network link between the two hosts; the two viewers of
one host reach each other over that host's private address, not loopback). At `-DropTick` the third viewer closes every link of its
own, holds the automatic reconnection for `-PressMs`, then presses the Rejoin entry (the call its button makes) and plays on.
`-SaveTick N` makes the host ask for one agreed save at tick N, so the base the returner receives is fresher than the tick-zero one.

`tools/rig/lan_rejoin_acceptance.py verify` reads the receipts and fails closed: the events in order (`rejoin.jsonl`: drop, offered,
pressed, synced), equal state hashes on every tick all three viewers completed, equal hashes after the sync tick, the returner's own
gap, one final state, no desync, clean exits. It also reports the longest pause each survivor saw (the longest wall gap between
two completed ticks from `tickwall.csv` around the incident, against that peer's median tick time), the returner's time from the
drop and from the press to the sync, the age of the base at the drop and the ticks replayed. The dropped viewer's `rejoin-*.png` are the Rejoin entry and every stage it
passed. The one-host variant is `tests/presentation/renderer/test_viewer_galactic_3viewer_rejoin_lan_runtime.py` (GPU label).
The rejoined viewer's own replay record starts at its restored base, so replay equality is not part of this case.
