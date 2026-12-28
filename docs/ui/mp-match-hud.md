# Multiplayer match HUD

This note scopes the readability and player-overview work reported during multiplayer
playtesting (legacy EAWR-4484, EAWR-4485). It changes no viewer code. Retail observations,
source-audit findings and proposed EAWR behaviour are recorded separately below.

## Evidence and limits

The private capture index and original PNGs stay outside the published repository.
Retail images must never be committed. A still proves the visible state at its capture
time; it does not establish update cadence or departure behaviour.

The existing two-peer release-gate capture shows our Coruscant space match with the
tactical command bar and minimap, and no visible player-name overview. It is a normal
running state, with no connection incident visible. It cannot establish how an incident
message or its buttons look. The sealed player runtime predates the galactic shared-clock
overlay, so the latter is assessed separately from source.

Fresh synthetic recovery-state captures with the sealed **v0.2.6** player DLL
reproduce the reported appearance in all three inspected states: reconnect/grace,
desync-paused and recovered. White message lines sit directly over the lit space
scene. Quit Game, Save and Okay appear as plain captions, without visible button
strips or a surrounding recovery frame. The recovered state's incident header and
Save caption are likewise unbacked. These are production-renderer observations with
injected network state, not real connection-failure measurements. The normal two-peer
capture and these synthetic captures serve different purposes.

The tested galactic multiplayer harness cannot enter the stock campaign because
observer ownership is still being repaired (legacy EAWR-4470, EAWR-4475, EAWR-4480, EAWR-4481).
There is no reachable galactic notice capture in that build. The coordinator therefore
considers tactical skirmish the likely origin of the owner's report; that is an
inference about the report, not an observed retail or galactic rendering fact.

Retail release capture, 2026-10-21: Coruscant Siege, single-player space skirmish,
local Empire against Rebel Easy AI, 1280 by 720. The map name was checked in battle.
The ordinary starting HUD has no visible player-name/colour overview at bottom right;
the command bar ends before the right edge and the remaining area shows the world.
The session used the Highest graphics pin, capture-mod no-fog and a pinned environment.
This is a UI/layout observation, not a lighting or pixel-parity comparison.

The owner's recollection of a bottom-right names and colours panel in multiplayer
remains unverified until a capture demonstrates it. Fields, row order, team grouping,
visibility trigger, update timing, leave and defeat states must not be inferred from
the lobby or from this single-player screenshot. The paired retail LAN attempt was
refused before its second game launched because prior capture tasks remained on that
host. Both owned leases were released and the one started session was stopped; no
multiplayer player-overview, chat or departure behaviour is claimed from that attempt.

Retail release land capture on the same date: Naboo Incursion, local Empire against
Rebel Easy AI, 1280 by 720, Highest pin, capture-mod no-fog and pinned Noon_Clear.
The in-battle map-name check passed. Its normal HUD likewise shows no player-name
overview. Escape opens a centred translucent gold panel over the battle. Its dark
horizontal button strips have yellow rims and white captions, in this order:
Save Game, Load Game, Options, then a larger gap, Quit Game, Resume Game.
This capture establishes their idle appearance only; hover, pressed, disabled and
multiplayer-specific menu differences were not measured by this single-player run.

## Audited presentation paths

The source audit below is at `2af9ab2bc8abfdc6d1d0aac3125d0da8c1abb1a7`.
Later skin fixes do not invalidate the sealed v0.2.6 observations above.

| Surface | Audited implementation | Reuse direction |
|---|---|---|
| Tactical LAN status and recovery actions | `apps/viewer/src/map_mode_hud.cpp`: `LanStatus`, `LanLeave`, `LanRejoin`, `LanSaveDiagnostic` use `EawrUiLabel`, `EawrUiButton` and `EawrUiFrame`; the overlay is assigned `hud->hud()->get_theme()`. The v0.2.6 synthetic eye-check still shows captions without visible skin. | Preserve these components; trace whether this separate canvas branch receives the effective mounted HUD theme, then verify nonempty skin textures and font roles. Class names alone do not prove styling is active. |
| Tactical incident header | The same file creates `LanIncidentText` and `LanIncidentSave`; the text has no separate backing frame. | Use the shared frame/text treatment where contrast needs it, while preserving the distinction between a nonblocking notice and a blocking recovery panel. |
| Galactic LAN notice and clock controls | `apps/viewer/src/galactic/galactic_lan_hud.cpp`: a plain Godot label at fixed coordinates has a one-pixel shadow; four plain Godot buttons expose pause/resume and speed. | Inherit the mounted HUD theme and use the styled kit, with layout in the HUD reference space. Keep existing callbacks and gameplay gates. |
| Tactical pause, Begin and results | `src/presentation/godot/ui/battle_overlay.cpp` mounts the pause shell and result dialog; `EawrOverlayButton` is an action wrapper with caption/optional rollover. | Preserve the mounted shell. The action wrapper alone does not provide a framed push-button skin. |

The reusable kit is in `src/presentation/godot/ui/kit.hpp`: `EawrUiButton` draws the
loaded left/middle/right button pieces in normal, hover, pressed and disabled states;
`EawrUiLabel` uses role-based gradient, emboss and outline; `EawrUiFrame` supplies the
shared frame; `EawrUiList` supplies a framed list and skinned scrollbar. These are the
same controls used by the lobby. `apps/viewer/src/lan_lobby_screen_chat.cpp` shows how
chat kinds select row colours. Use loaded theme values and localized captions rather
than copying retail textures or choosing a new fixed palette.

`src/presentation/godot/ui/tactical_hud_build.cpp` already loads the dialog catalogue,
atlas, fonts and reference-space theme model for the result dialog, then assigns the
built Godot theme to that dialog's frame. Reuse that construction path for network
overlays instead of assuming the tactical command-bar control itself owns the UI-kit
theme. Verify this diagnosis in the fix by inspecting resolved button/frame textures
and repeating the same three synthetic states with the mounted skin visible.

## Implementation work and acceptance

### Readable multiplayer messages and recognizable buttons (legacy EAWR-4484, EAWR-4493)

Scope the fix from captures of each affected state: running, waiting, recovered,
departure, shared pause/speed and refusal. Distinguish tactical and galactic surfaces;
the current tactical recovery panel already uses the kit. Apply the loaded font roles,
contrast treatment and button skin consistently, reusing the components above.
The v0.2.6 capture establishes a visible skin failure; theme propagation is the
source-backed investigation target, not a proven root cause or a completed fix.

Acceptance:

- Show the message over both bright and dark lit battle backgrounds at the supported
  UI scales; captions remain legible, wrapped and inside their frame.
- Every actionable button has visible normal, hover, pressed and disabled states,
  with its displayed rectangle matching its input rectangle.
- Capture the actual tactical recovery/incident and galactic clock controls. Retain
  current pause authority, recovery actions, refusal lifetime and input gates.
- Decorative text and empty panel areas preserve world input; blocking recovery
  controls prevent accidental orders where the existing policy requires it.

### Player names and colours during a match (legacy EAWR-4485, EAWR-4496)

First establish the retail presentation from an in-match capture. The requested
bottom-right location is an owner preference while its retail provenance is unverified.
The implementation should consume the admitted match roster and its resolved lobby
palette. Do not derive identity from transport index, faction colour or current unit
ownership, and do not add a second simulation roster.

Acceptance:

- Show every admitted active seat with its lobby name and resolved seat colour,
  including AI and human seats, without inventing extra retail columns.
- Keep stable seat identity through defeat, leave and reconnect. Match retail row
  retention and status styling only once captured; record an explicit EAWR choice for
  any state still unverified.
- Fit the maximum supported roster and long localized names without covering the
  minimap, command slots, reinforcement controls or message actions at supported scales.
- Supply normal, full-roster, leave/defeat and reconnect eye-checks beside the retail
  reference. A source audit alone does not satisfy visual acceptance.

## Players list on the multiplayer galaxy map (legacy EAWR-8803)

A project addition, not a fidelity item. Retail has no player list on the galaxy map of a multiplayer campaign: the multiplayer
History chart draws the local faction only (GREF-03), the in-game chat is `IDD_INGAME_CHAT_DIALOG`, and the only name, faction,
colour and team rows of retail are the lobby's (`IDC_PLAYER_NAME_n`, `IDC_PLAYER_FACTION_n`, `IDC_PLAYER_COLOR_n`,
`IDC_PLAYER_TEAM_n`). The owner asked for the list in the 2026-11-27 six-human playtest (who plays which faction, without leaving
the map). The tactical overview above (legacy EAWR-4485) stays its own item.

| ID | Rule |
|---|---|
| GLR-01 | The Player List key-map action opens or closes the list in a multiplayer (LAN or online) galactic session. The list is closed when the match starts. |
| GLR-02 | One row per human seat, in lobby order (a co-op faction lists each of its humans), then one row per AI faction in seat order. The neutral player and script seats are not listed. |
| GLR-03 | A row shows the faction's owner colour as the map draws it (the colour chip), the lobby name (`Computer` for an AI faction), the faction's name, and a state: `You`, `Host`, `Waiting` (the shared clock waits for that peer), `Left the game`, `Lost connection`, `Left`, `AI`. |
| GLR-04 | The rows come from the admitted match roster and the live departures only. Planets, credits, fleets and any other world fact are never listed: they are fogged. Nothing is saved, hashed or replayed. |
| GLR-05 | Names and faction names that do not fit their column are cut at a character boundary and end in three dots. A departed seat is dimmed. Every word (the states, `Computer`, `Player`) is a `TEXT_EAWR_ROSTER_*` key of the project text table (a language or mod table overrides it); faction names come from the data. The rows are rebuilt only when the roster changes (a fingerprint of the seats, departures and waits is compared each frame). |
| GLR-06 | Once the match has ended, the key does nothing and the list stays as it was, readable. The panel is drawn on the command-bar route (GLR-10), not with the dialogs' theme: no new palette. |
| GLR-08 | Grouped by faction (owner 12-03, K1203 picture of two Rebel humans repeating "Rebel" and its colour): a faction held by two or more rows is ONE faction line (its colour chip and its name once) with its players listed under it, indented, by name only, each keeping its state tags (`You`, `Host`, `Waiting`, `Left the game`, `Lost connection`, `Left`, `AI`). A faction with one row is one line as in GLR-03. Groups follow the order of their first row (GLR-02 order is unchanged); a player who leaves stays under the faction (no reflow, the player is dimmed; the faction line is dimmed once all its players are gone). The grouping is the pure helper `roster_group_lines` (`include/eawr/presentation/ui/roster_groups.hpp`, rules RG-01..RG-04), shared with the battle roster strip. |
| GLR-09 | Colours stay as GLR-03 and the co-op rule (`docs/ui/gc-mate-colours.md`): the faction line carries the faction colour; grouped players carry no chip, except the players of the viewer's own faction, whose own match colour (the colour their units wear in a battle) is shown beside their name, because the co-op humans of one faction have distinct colours. No new colour rule. |
| GLR-10 | The list uses the command-bar route, the same authored-data path as the production tray and the skirmish roster (MPR-02): the frame art and the text look of the mounted skin's entry and header templates, placed by the layered `Data/XML/RevisedMpRoster.xml` (the `Galaxy` candidates below the leader portrait buttons, `Galaxy_Max_Rows`; our own presentation choices, not retail values). The rows and their content rules (GLR-02 to GLR-05, GLR-08, GLR-09) are unchanged; a faction line counts as a row. A layer with no definition or a switched-off one shows no list and logs nothing. A skin without the entry template shows no list and logs one warning (`EAWR-UI-MPR-002`). A rejected definition logs one warning (`EAWR-UI-MPR-001`) and the last valid lower one stays in use; without one there is no list. No dialog look is substituted. Rows beyond `Galaxy_Max_Rows` are not drawn, and the first time that happens in a match one warning gives the number left out (`EAWR-UI-MPR-003`). The panel has no z index of its own (0), so the command-bar shells, the build tray and every other HUD part with a higher one draw over it where they meet. The panel is display only and takes no pointer event (the map keeps every click). |
| GLR-07 | The tactical battle HUD is unchanged. A row marker for the current battle is not drawn yet (no battle-membership fact reaches the galaxy HUD without new wire). |

Contracts: `tests/net/galactic_lan_hud_tests.cpp` (`players_list`: rows, order, states, clipping; `players_list_grouping`: the faction lines).

## Player roster in a multiplayer skirmish battle (legacy EAWR-9181)

A project layout. The debug build starts the tactical player display hidden and its key cycles three states in a skirmish. The galaxy list and tactical list use the same key; the owner also requested the tactical list in a multiplayer campaign battle as an addition, with one layout only (MPR-07).

| ID | Rule |
|---|---|
| MPR-01 | A multiplayer skirmish battle starts with the list hidden; `TOGGLE_PLAYER_LIST` (P by default) cycles the full list, compact list and hidden. Both layouts stand left of the research dock while it is shown; without the dock, or when there is no room beside it, they use the top right corner, where a wide list can still cover a shown dock. Single-player, replay and a skin without the roster definition show nothing. The roster hides with the rest of the shell (the interface switch). |
| MPR-02 | The tactical list (and the galaxy Players list, GLR-10) uses the mounted mod's production-tray frame and text, placed by layered `Data/XML/RevisedMpRoster.xml`; one board draws both. The faction icon comes from the mounted faction data; player chips use the match colour. Columns are measured from their content. |
| MPR-03 | Rows show the name, player colour, faction icon, team and state; ping is shown only when measured. Names and factions come from the room lobby, teams from the battle snapshot. |
| MPR-04 | Credits are not shown in the compact overview. |
| MPR-05 | The roster is read-only presentation: it never sends, saves, hashes or replays anything, never takes a click (the world keeps every pointer event) and never reads the simulation back. `Out` is derived from the published snapshot (no standing instance, or an intentional quit), so every peer shows the same mark; it is a presentation mark, not the victory rule. |
| MPR-06 | The session publishes one small per-seat view (`LanView::roster`: name, faction, colour, team, local, durable `departed`, ping or unknown) built from the setup offer, the room lobby, the transport link stats and the departure events; the departure state is kept per seat because `LanView::departure` only holds the latest event. |
| MPR-07 | Owner-requested addition: a multiplayer campaign battle exposes the same initially hidden player list, using its campaign session roster, with ONE layout, the compact list (owner 12-08) (legacy EAWR-9967). The key is two-state: the first press shows the compact list, the second hides it; the full panel (MPR-01's second layout) never exists in a campaign battle. Retail has no player list in a campaign battle (debug build: the three-state display is skirmish-only), so the skirmish's states are not copied there. The compact list does not cover the right-side icons (research dock, ability buttons, hero tray); a real-window test per mode checks the list box against them. |

Contracts: `tests/ui/mp_roster_tests.cpp` (row order, allies' credits filter, bystander tag, eliminated, departed, ping, the layered definition and the shipped file, the place beside the research dock, the cut-rows warning).
