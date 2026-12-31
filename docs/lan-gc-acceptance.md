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
every joiner claims the next playable faction (the room allows up to eight human sides), so the three humans are three sides, and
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

`tests/presentation/renderer/test_galactic_mp_quick_save_runtime.py` starts a new two-viewer campaign the same way and presses F6: the
box must say that quick save is not available in multiplayer and how to save. It keeps a picture of the box on each side.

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

### One host, one command: the hot join smoke run (`tools/rig/Invoke-HotJoinSmoke.ps1`)

`pwsh tools/rig/Invoke-HotJoinSmoke.ps1 [-Ref <commit>]` runs three stock viewers on one GPU host over loopback: the host, a player
who stays, and a third player who leaves the running game at `-DropTick` and comes back. It builds the viewer of that commit on the
build queue (or takes `-ViewerArtifact`; `-BuildOnly` stops after the build), stages the project files of the same commit, takes the
whole host through the rig queue and gives it back on every exit path. It needs no firewall rule or mod, and this scenario no relay.

`summary.json` has one row per check with `pass` or `fail`: all three viewers played, drew on the host's own GPU and ended cleanly,
the match checks of the rejoin verdict above, and the memory record. `usage` holds the working set (RAM held), commit (private
memory) and CPU of every viewer, the host's free memory and commit charge, and the used GPU memory; `usage.csv` has every sample. The run is refused
when the host starts below `-MinFreeMiB`, and `tools/rig/peer_usage.py` ends this run's viewers when the host's free memory stays under its floor.
`-Machine` names the host (one or more GPU host names; the first free one is taken).

`-Scenario newcomer` is the join of somebody who was never in the match. Two viewers start an online room of eight places on a relay of the
run's own (the same commit's `eawr_relay_server`, on the host's loopback address, stopped again at the end; `-RelayExe` names a built one). The
third viewer waits outside (`--eawr-gc-online-newcomer <file>`) until the host's viewer writes `newcomer.request` at `-NewcomerTick`, asks for a
seat over the relay like the lobby's code field does, and the host's viewer answers yes on its own question: beside the players of the first
faction the match offers. Every viewer writes `newcomer.jsonl` and pictures (`newcomer-*.png`). The verdict needs the same state on every tick the new
person played on all three viewers, no missing tick for the two players, an order of the new person that ran in the host's game, and an agreed save of all three
after the join (`-SaveTick`, 600 ticks before the end unless given). Battles are resolved at once, because nobody comes in during one;
`-FightBattles` lets them be fought.

`-Scenario takeover` is the same run, but the host's viewer gives the first faction the computer plays instead. The verdict then also needs
the computer's seat of that faction to rest on both players from the takeover on, and in the new person's game.

To run it after a merge: `-BuildOnly` first, so no rig slot waits for a build, then the same command without it. When a host has to be
emptied of other work first, take the lease with `Invoke-RigQueue.ps1 -Action Enter -Kind suite -Measurement no -Machine <host> -TokenFile <file>`,
start the run with the token in `EAWR_RIG_QUEUE_TOKEN` once the host is empty, and give the lease back with `-Action Exit -Token`.
The run itself takes two to three minutes on a 16 GB host with a 6 GB GPU: the three viewers together need about 6 GB of RAM and 7.5 GB of commit.

### Online runs on a private relay (`tools/rig/Invoke-OnlineRejoinAcceptance.ps1`)

The same three viewers can meet in an online room instead of on a LAN address, to qualify rejoin over the relay path. The run starts
its own relay from the repo's relay server build (`-RelayExe`, an `eawr_relay_server.exe`; the cross build's job outputs hold one)
on `-HostMachine`, with a throwaway certificate and a config of its own (`tools/rig/rig_relay.py`: public address limits raised for
three viewers on two addresses, the service's own 300 s hold of a lost room seat left alone), and stops it when the viewers are done.
No deployed or shared relay service is ever addressed, and nothing here changes one. The viewers take
`--eawr-gc-online-service <address:port> --eawr-gc-online-pin <sha256>` and either `--eawr-gc-online-host` (the host viewer opens the
room through the same settings path as the lobby screen and writes its four-character code to `online-code.txt`) or
`--eawr-gc-online-code-file <file>` (a joiner waits for that file and joins the room by its code).

Network cut: with `-NetCut` (the default of the online script) each drop is also a real network cut. The dropping viewer writes
`drop-<n>.request` at its drop tick; the script then adds Windows firewall block rules for that viewer's own engine files (each viewer
runs as its own program, hard links under `out/<role>/engine`) in both directions and lifts them `-BlockMs` later (default: three
seconds before the press). The remote job lifts the rules in a `finally`; the script's own `finally` stops the job and removes every
run-owned rule on both hosts by name and fails the run when one is left; rules of a run that died hard are removed at the start of the
next. `-DropRole host|join1|join2` picks who drops (the host's loss is the case where the room's host is away), `-SecondDropTick`
arms a second incident of the same match (`EAWR_GC_REJOIN_DROP_TICK` takes a comma list), `-Expect released` is the run whose press
comes after the hold ran out: its verdict needs the returner's `unavailable seat_released` row and the survivors on one state.

The press of an online run does not depend on the Rejoin entry being on screen: whether the entry shows while the match still
waits for the player is the product's choice. At `-PressMs` after the drop the viewer releases the held repair and sends the press
(`EAWR_GC_REJOIN_RELEASE_ONLY`; `rejoin.jsonl` says `pressed` with `release-only`). If the match waited and resumed where it stopped
(no base transfer) the sync row says `resumed=1`, the verdict needs no `offered` row before such a press and no gap in the returner's
ticks; a match that did not wait ends in the usual `gave_up` or `unavailable` row.

With `-DropRelayConnection` the relay host also resets the dropped viewer's connections to the relay at the moment of the cut, so
the relay learns of the loss at once, as it does when a game is closed or crashes, and its hold of the seat starts then. Without it
the relay learns of a silent cut only after its idle timeout. It needs the dropping viewer to be `join2`, the one viewer on the
joining machine. Only connections owned by the run's own private relay program are reset.

### Two players, and two players away at once

`-Players 2` runs a two-player match: the host on `-HostMachine` and `join2` on `-JoinMachine`. With three players `-OtherDropRole join1
-OtherFreezeMs <ms>` (and `-Watch`) freezes a second viewer once the host's match has let `-DropRole` go: the match is down to the host,
the second one comes back by itself first and the first one returns last. It is frozen, not cut, because it may share the host's
machine. The verdict (`verify_both_away`) needs exactly that order in the host's own record of the empty seats, equal hashes whenever
a player is present, and one final state. Online the first player must be back within the relay's 300 s hold of its seat.
`-ReturnSaveTicks` is refused here: this verdict does not judge it.

### Mods, long cuts and the waiting players

`-ModChain <id>,<id>,...` (leaf first) mounts a workshop chain in every viewer; `-HostModFolders` / `-JoinModFolders` name a
host's folders where they are not beside the host table's mod (both hosts need identical files). `-HostRunRoot` / `-JoinRunRoot`
move a host's run folder off a full lab drive, and `-AutoResolve` resolves every battle instead of fighting it (memory: two
viewers of one host). A large mod on a slow disk needs `-SetupSeconds` (lobby launch) and a
larger `-TimeoutSeconds`; `-GiveUpMs` is how long the returner waits after the press delay. With `-Watch` the two viewers that
stay write `survivor.jsonl` and a picture of the waiting dialog, the Keep the seat open choice, the freed seat and the return;
`-Removal yes` requires that the seat was freed and filled again, `-Removal no` that it was kept. A player whose seat was freed
presses Rejoin a second time from its Rejoin screen. With `-SaveTick` after the return the verdict also requires one agreed save
by all three viewers after the sync tick. `-ReturnSaveTicks 4500,8000` asks for further saves while the returner is on the way
back; the verdict then requires that both others agreed them and that the return went on with the one base it was sent.
