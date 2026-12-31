<a id="lan-lobby-and-staging-2940"></a>

# LAN lobby, host options, staging and direct connect (legacy EAWR-2940)

The LAN part of the multiplayer flow of the retail game, rebuilt from the dialog resources of the loaded
data. Catalogue rows: MNU-25 to MNU-29 in [menu-screens.md](menu-screens.md). The screens sit on the existing
LAN match (host by port, join by address, setup offer, accept, start); nothing here changes the lockstep, the
replay or a world hash. The game list, lobby players and lobby chat come from a `LobbyGameSource`, the seam a
discovery layer plugs into (rules LLB-10 to LLB-12). Evidence keys are those of the catalogue: **E-DBG** is the FoC debug build (read-only,
2026-10-11), **E-RC** the retail dialog resource script, **E-XML** the effective XML.

## Flow (rules LLB-01 to LLB-09)

| ID | Rule | Evidence | Status |
|---|---|---|---|
| LLB-01 | The LAN lobby is a full-screen opaque dialog. Cancel and Esc shut the LAN session down and return to the **main menu**. | E-DBG | done |
| LLB-02 | Host opens the host options page in its LAN mode (the page the internet lobby also uses). The game name edit takes 24 characters, the password edit 16 and shows as a password; the clan combo and its caption are hidden. An empty name refocuses the name edit. Create stores the last game name and opens the staging as host. | E-DBG | done; password disabled (D-b), clan hidden |
| LLB-03 | The host options list the four retail game types (campaign, land, space, control points) with a description each; this build can play the space one. | E-DBG, E-XML | done; the other three are listed disabled |
| LLB-04 | Join, or a double click on a game, checks in this order: a game is selected, the version matches, the game has an open seat (total minus filled, LLB-05), the player's name is not already in the game (compared without case), the password. Each failure is a **red line in the lobby's chat list**, not a box. A good join leaves the lobby and opens the staging as joiner. | E-DBG | done; the password step is a refusal (D-b) |
| LLB-05 | The game list rebuilds once a second and has five columns at fixed fractions of the list's width: name, game type, players, map, ping in ms (`?` when unknown). Retail shows the players as `n/max`. **Project rule, an owner request:** a LAN room shows `filled (humansP)/total`, e.g. `4 (2P)/4` (legacy EAWR-4576). Filled seats are the ones that are not open: humans, AI and closed rows; the total is every row of the map (a campaign room: what it admits). The column sorts by the filled seats. An online room keeps `n/max` (members of its published size): the relay's room listing carries no AI or closed seats yet. Games with a password are yellow, a game of another version dark orange. | E-DBG | done; colours approximate (unverified) |
| LLB-06 | The filter page sets the game type, a minimum and maximum player count (2 to 9) and a maximum ping (100 to 1000 in steps of 100); both player limits compare the game's slot count (the total, not the filled seats), and a ping limit hides a game with an unknown ping. | E-DBG | done |
| LLB-07 | The name edit takes 20 characters, the colour combo lists the nine multiplayer colours, the chat edit takes 128. Changing the name or colour writes the profile and tells the others. While the profile still has its default name the name edit has the focus. | E-DBG | done; the standalone mode opens from the profile's network name and colour and writes both back when they change (`profile_changed`, `--eawr-profile-file` names a test's own file) |
| LLB-08 | The staging has one row per `IDC_PLAYER_NAME_n` gadget of the dialog (nine in retail). The host's row choices are none, open and three AI levels; a joiner sees blanks. The host sees the map list, the preview and the options button; the joiner sees none of them and the start button reads Accept. Esc and Cancel leave the game and return to the lobby. | E-DBG, E-RC | done; see the gaps |
| LLB-09 | Start (host): a map is listed, at least **two humans** are in the game (AI do not count), then the teams: two or more assigned teams, one faction per team. Accept (joiner): the map is available, then the same team checks. Each failure is a **red line in the staging's chat list**: `TEXT_LAN_HOST_MIN_PLAYERS`, `TEXT_LAN_HOST_NOT_ENOUGH_TEAMS`, `TEXT_LAN_HOST_MISMATCHED_FACTIONS`, `TEXT_MAP_NOT_AVAILABLE_TO_PLAY`. The host's Start button is enabled while two humans are in the game and all have accepted. | E-DBG, [WSS-16 to WSS-18](../behaviour/walks/skirmish-setup.md) | done; the mismatched-teams key of the legacy map branch is not modelled (WSS-19) |

## What the trace settled

- **The two 620 by 520 dialogs (MNU-28a) are not used.** The debug build never names the LAN host or LAN join
  dialog, so there is no caller to match. Hosting goes through the host options page (MNU-27) and the staging
  (MNU-28). They stay unbuilt.
- **Direct connect (MNU-29) has no retail caller either.** The debug build never names its dialog or its
  gadgets. We keep it because the lobby's discovery cannot cross every network: a small extra button on the lobby
  opens it. It is an EAWR addition, not retail behaviour.
- **Validation lines are chat lines.** The catalogue rows MNU-21 and MNU-28 said "a message box". For the LAN
  staging the debug build writes the lines to the chat list in red. The shared message box is used for the cases
  retail uses a box for: a refused or dropped connection here.
- **Chat sounds.** The lobby plays the send sound on a sent line and the receive sound on a received one. The
  debug build asks for `GUI_Common_Chat_Receive`, the effective sound data spells the event
  `GUI_Common_Chat_Recieve`. The screen takes the name from the data: an event with the asked-for name, else the
  one event within one edit of it (here a swapped pair of letters). It emits `sound_requested(<resolved name>)`
  and neither spelling is in the code.

## The game source seam (rules LLB-10 to LLB-12)

Retail's LAN lobby is built on UDP broadcasts from each player. The remake's transport has host-by-port and
join-by-address only, so the screens read what a lobby lists from one small interface,
`LobbyGameSource` ([lan_lobby.hpp](../../include/eawr/presentation/ui/lan_lobby.hpp)). The discovery layer
below implements it.

| ID | Rule |
|---|---|
| LLB-10 | The lobby tells its source its **presence** whenever it changes (in the lobby, hosting a game with its name, map, game type, TCP port, humans, filled seats, slot count and password flag, or joining a game) and reads the games, the players and the chat lines back once a frame. A source never blocks the frame. |
| LLB-11 | A game in the list carries its name, map, game type, address (`<ip>:<port>`), players (humans), filled seats and slot count, a password flag and whether its version matches (a game of another version is listed and refused at Join). A locked game (the host left the staging for the battle) is not listed. |
| LLB-12 | A chat line carries a scope, the lobby or one game's staging, and the sender's name. A line of another scope or another game is not shown. The lobby's own lines are shown at once and sent to the source. |

Without a source (none given) the list stays empty and a typed address still joins: the direct-connect page
(MNU-29, an EAWR addition) is the way in. `FixedLobbySource` lists a fixed set of games and players, replays
queued chat and remembers what was announced and sent; it feeds the contract tests and the standalone mode's
`--eawr-lan-game` and `--eawr-lan-player` fixtures, so the screens' list, filter, sort and join are tested
without a network.

## Discovery over UDP (rules LLB-13 to LLB-17)

Retail's LAN lobby is built on UDP broadcasts from each player. The remake had no discovery, only host-by-port
and join-by-address, so there is one: small UDP datagrams, [lan_directory.hpp](../../include/eawr/net/lan_directory.hpp)
and [lan_broadcast.hpp](../../include/eawr/net/lan_broadcast.hpp), put behind the `LobbyGameSource` seam by
`BroadcastLobbySource` (`apps/viewer/src/lan_broadcast_source.hpp`). The format is our own; no claim is made
that it matches retail's datagrams, so a retail client and this lobby do not see each other.

| ID | Rule |
|---|---|
| LLB-13 | A viewer sends its **presence** about once a second to the broadcast address, to the loopback address (a second viewer on the same machine) and to any extra port: name, colour, where it is (in the lobby, hosting a game, joining a game) and, for a host, the game's name, map, game type, TCP port, slot count, humans, filled seats and password flag. A player not heard for five seconds is gone. |
| LLB-14 | A game in the list is a hosting presence at the sender's address and the announced TCP port. Its player count and filled seats are the host's own announced counts; until the host has announced them the player count is the host plus the presences joining the game by name, and no filled count is shown. The version matches when the protocol number and the build identity are equal; a game from another build is listed and refused at Join. |
| LLB-15 | **Chat** is a datagram with a scope: the lobby or one game's staging. A line carries a per-sender sequence number, so one that arrives twice (a sender with several targets) shows once; a viewer's own datagrams are ignored. |
| LLB-16 | The match itself is unchanged: the joiner connects over the TCP transport to the address in the list, and the transport's setup offer, accept and start run as before. The UDP datagrams never enter the lockstep, the replay or a hash. |
| LLB-17 | The directory bounds what the network can make it hold: at most 256 players, 256 chat senders remembered (for 60 seconds), 64 listed games (the rest are counted, not listed) and 256 queued chat lines. A datagram from a new sender past a bound is dropped; entries expire, so the room frees up again. |

Wire format (little-endian, at most 1200 bytes): magic `EWLN`, version byte (3), kind byte (1 presence, 2 chat),
sender id (u64, random per running viewer). Presence: protocol (u32), location (u8), colour (u8), flags (u8: bit
0 password, bit 1 locked), TCP port (u16), slot count (u8), humans (u8), filled seats (u8: humans, AI and
closed), then the build, name, game, map and game type as length (u8) and UTF-8 bytes. Humans and filled are
both 0 while not announced. Chat: scope (u8), sequence (u32), game and name as above, then the line as length
(u16) and UTF-8 bytes. A datagram with another magic or version, truncated, with trailing bytes or with counts
that disagree (humans above filled, filled above the slot count) is dropped.

Text from the network is untrusted (legacy EAWR-3014). The decoder reads each field whole, so the next one stays aligned, then replaces every invalid UTF-8 sequence (truncated, overlong, a stray continuation byte, a surrogate, past U+10FFFF) and every NUL with one U+FFFD and cuts the field at its limit (255 bytes, chat 400) on a character boundary. The encoder applies the same rule, so what is sent is valid too. Nothing the lobby lists or shows from a datagram is invalid UTF-8.

The default port is 47625. A viewer listens on its own port and sends to the ports in its list, so two lobbies on
one machine use different ports and name each other's (the retail `BroadcastPort2..4` idea). A broadcast does
not cross a router and may meet a host firewall's prompt; the loopback path and the unit tests do not need the
network. With `EAWR_NET_LOOPBACK=1` (every rig run) the lobby, hosted games and joiners bind 127.0.0.1 only and no prompt
can appear. A cross-host check is the owner's.

## Authoritative LAN staging

The staging screen uses `net::LobbySession` over the admitted reliable LAN streams.
Discovery still lists games and carries lobby-wide chat; it cannot edit a room's roster,
readiness or chat. The host publishes revisioned map/options and individual player rows; players
request their own name, colour, faction, team and an unoccupied human row. Loaded map/team/palette
validation applies before publication. A repaired map and its player assignments commit
as one revision, so a joiner never sees an invalid intermediate configuration.

Every human accepts the current choices explicitly. The host's existing load-game gadget
is reused as an Accept control; its Start remains separate. A Galactic Conquest host has no
Accept control: its Start is its acceptance and its seat always shows as ready, as in the original (retail capture 2026-12-21) (legacy EAWR-8887). A changed map, options,
assignment or colour clears all readiness, while names and chat keep it. The host can
remove a remote seat with the localized Kick entry in that owner row's name dropdown.
A ban follows the admitted connection generation. A fresh two-human LAN connection
can refill the vacant transport index with a new stable seat ID; it does not inherit
readiness. The old edge flushes its notice and close in a bounded room-only retirement.
The listener is reopened only by the host while staging has a vacancy; mesh and
confidential recovery admission keep their separate owners.
The local name edit and owner-slot dropdown share the loaded name-cell rectangle.
These are EAWR staging additions following [the lobby design](../net-online-lobby.md),
not newly claimed retail controls. The room's chat is host-sequenced and bounded by the
core history/rate limits; UDP game chat is ignored once the authoritative room exists.

Accept prepares the selected setup from local installed data on a background worker.
The same `prepare_skirmish` and `lan_recording_setup` helpers build the live scene's
canonical setup. Start freezes those bytes and enters the existing `SetupSession`;
no tick-zero state is published until the live adapter binds its actual context, and
no simulation tick advances through the loading barrier. A kicked player or a lost host
gets the distinct localized terminal notice. This slice covers LAN sources only and
keeps the existing transport/owner capacity; online room admission and nine-seat
presentation remain separate work. Leaving during the live loading handover is a
transport drop; a canceled Start ends that room through the existing terminal flow.
The core's deferred peer closes are flushed by the current I/O owner in both staging
and the live driver.

## Online half of the same screen (ticket I, slice 2)

The `Online` button on the selector swaps the screen's `LobbyGameSource` for an `OnlineRoomSource`
(`include/eawr/net/online_lobby_source.hpp`); the dialog, the sort headers, the name and colour
edits, the chat list and the staging are the same controls. The viewer takes the source through
`EawrLanLobby::Options::online_rooms`; null leaves Online listed as "not available in this build
or service configuration". The standalone mode feeds a fixed source from `--eawr-online-room`,
`--eawr-online-password` and `--eawr-online-list-failed` (no network).

- **Rows.** Name, host (in the type column; the header reads `Host` and sorts by host), occupancy over
  capacity, map and ping (`?`: the service round trip is not the game's). A password room is drawn
  in the retail yellow with a small padlock before its name. Ten rooms make a page; `<` and `>` step
  pages, `Refresh` asks the source for a fresh list now, and the line under the list says why it is
  empty or unavailable.
- **Running games** (hot join, our addition). A started campaign whose host takes new players stands in the list too: `In progress, 2 free
  seats` and then the campaign in the map column. The source asks the relay every five seconds while the player looks at the list, on a
  connection of its own, and never again after a relay that does not know the question. Join asks the host for a seat; a private game
  asks for its password first. The row names no player. The standalone mode takes `--eawr-online-running <free seats>|<room>`.
  A LAN campaign shows the same way; there the host's own broadcast says so.
- **Join.** Join or a double click checks the room like LAN does (other build, full, taken name), then
  a password room opens a modal prompt (secret edit, OK, Cancel, Enter submits). A wrong password
  shows `The password was not accepted.` and a cooldown shows `Too many password attempts. Wait a
  minute and try again.`; both keep the prompt open, any other refusal closes it. The attempt is
  one at a time and cancellable. The password goes to the source only: not to the chat, the report or
  a log. An admitted join attaches the room's signalling scope with the directory admission
  (`LanMatch::join_admitted`; the source keeps its directory connection until the attach returns) and opens
  the shared staging.
- **Room code.** The field under the list takes the optional four-character code and attaches the room by
  its alias the same way. A pasted long invitation of the earlier two-player bridge is no alias: the room service refuses it.
- **Host.** `Host Online` opens the host options with the password edit enabled: empty lists a public
  room, a password makes it private. Skirmish player count is chosen with the staging rows (LLB-18),
  after creating the room. Each human has a separate row, faction, colour and Team. Set alliances
  with the Team selector on each staging row (LLB-08/09), with one faction per team. Shared sides
  and the human-side count remain separate galactic conquest controls. Room transport capacity is
  a fixed upper bound from the largest loaded map (a campaign room is always eight) (legacy EAWR-8820); its directory count describes admission capacity,
  while the occupied staging rows determine match players.
  The published state (`Listing your room…`, `Your room is listed.`, `Could not list your room.
  Trying again…`) shows as a notice line in the staging chat.
- **Chat.** The window shows the service's room chat. Slice 1's service has room chat only, so before
  a room is joined or hosted a typed line is answered with `Join or host a room to chat.`
- **Private rooms** show and publish no invitation code. A typed code always takes the invitation path
  (public/direct invites); a password room is joined only through the directory with its password.
- **Failures** are classified from the diagnostic code alone into curated text; no id, code, address or
  password is shown or logged.

## Joiner setup review

The shared LAN/online staging shows the joiner the selected map's local name and preview,
plus a read-only summary of the received space match options, before Accept. The host's
map controls remain hidden for the joiner; the map-list area displays disabled settings
rows. An options-only revision refreshes that summary without requiring a map or roster
change. This follows the owner's joined-game review requirement (legacy EAWR-3759); the host-only
visibility described in the earlier LLB-08 implementation no longer describes this screen.

## Nine-seat online staging

Directory and room-code joins obtain the agreed capacity from the attached room roster before
creating the mesh. Every skirmish human has a separate command seat and player row. A newcomer fills the next
Open row with a loaded-team faction and unused default colour (LLB-18). Joined members appear by
name on both host and joiner staging screens; AI rows keep their existing controls. The local
skirmish screen keeps its retail eight-row layout; a nine-start map enables the ninth network row.
For staging player names, a missing per-row skin font uses the first row's loaded font (legacy EAWR-4446).
This follows the owner's requirement that every slot look alike. Explicit row or dialog combo fonts and row textures remain
authoritative; row geometry still comes from the loaded dialog.
The **My connections** button opens a scrollable list of all room seats, including vacancies. It shows
your own named links as connecting, checking, direct, relayed or failed; a failed link says whether
relay was available. Closing the list restores the map/settings view. The host can Start only after
every pair in the room is connected and every human accepts the current setup. Its tooltip explains
an incomplete room mesh even when all the host's own links are open; the link count is explicitly local.

Edits remain available while staging. The team and faction checks run at Ready and Start, with
their reason shown once for the failed attempt. A newcomer who cannot reach an existing player
is refused with that player's name and the room keeps the seat available for another joiner.
Connection-state refreshes do not add chat lines. Confirmed battle departures name both affected
players in a banner that expires after ten seconds, and a removed player sees why they left once,
in the terminal dialog. See the [nine-player crew runbook](../net-online-playtest.md)
for the cross-network dry run and the logs to keep.

## Seat controls and match player count (LLB-18)

The control model is `presentation::ui::RowKind`, shared by the viewer and the staging codec.
The current map supplies the available row count. Closed rows have no record, Open rows are
explicit vacancies, and only Human and AI rows carry a faction, team and colour. AI rows retain
their Easy, Medium or Hard level. There is no separate skirmish player-count selector before hosting.

| Row | Host viewer | Joined human viewer | Source |
|---|---|---|---|
| Local host human | Fixed human; name, faction, team and colour editable | Read-only | Fixed local host: WSS-14. Network editing: project staging rule. |
| Joined human | Cannot retype; Kick frees the row | Own name, faction, team and colour editable; may select a vacant Open row | Owner-requested protection and project staging rule (legacy EAWR-4041). Retail remote-human selector remains unverified. |
| Open | Closed, Open, Easy AI, Medium AI, Hard AI | Read-only vacancy; own row selector can choose it | Choices: LLB-08 and WSS-14. Network join operation: owner-requested project rule. |
| Closed | Same choices as Open | Read-only vacancy; cannot take it | Closed/none choice: LLB-08. Network admission: project rule. |
| AI | Same choices as Open; faction, team, colour editable | Read-only; cannot replace it directly | AI choices: WSS-14 and LLB-08. Replacement: owner-requested project rule (legacy EAWR-4492). |

A new human takes the lowest Open row. To make an AI row available, the host explicitly switches
AI to Open first, then a newcomer joins it or an existing guest selects it. A leave, kick or move
leaves Open; the host may close it or add an AI. These network transitions are project choices
following the owner's request, not additional retail claims. An arrival with no Open row receives
a named refusal without closing the host's room. New arrivals choose defaults only from loaded
map teams, factions and unused multiplayer colours; vacancies keep no stale AI settings.
As a project rule following the owner's request (legacy EAWR-4492), a vacated/Open row takes
fresh loaded-team defaults when another human takes it, rather than the previous occupant's
faction. A human staying in a row keeps their chosen faction, team and colour when the host
changes Open/Closed/AI controls on other rows.

Editable skirmish staging is version 3. Its ordered occupied records carry row kind and AI level;
a separate ordered list names Open rows. Overlap, duplicate or out-of-range rows and unsupported
versions are refused. The authoritative human roster overlays those bytes on every peer, including
moves and departures. Match preparation receives only occupied rows: player count is Human + AI,
with neither Open nor Closed producing an AI fallback or a simulation player. The existing final
setup codec agrees those exact players, controller levels and setup bytes before the first tick.

An online room can start below its transport capacity, including sparse transport indices. Every
pair among the admitted humans must be verified and every human must accept. Roster-lock protocol 1
compares the relay's exact membership revision and attached-seat mask. A pending reservation,
attachment or membership change refuses Start without locking the room; the named reason asks
players to wait for the roster and accept again. The host waits for the relay's locked-roster
confirmation before publishing commitment. A relay predating this operation is refused by name
and needs an update; the client never treats enqueueing Lock as confirmation. A departure or
cancellation while confirmation is pending closes the room with a named instruction to create a
new room, since the remote Lock may already have succeeded. An explicit service comparison refusal
keeps staging open for another attempt. Galactic conquest
keeps its existing staging and lock path.

## Fidelity list: gaps this note does not close

- **No room-less online chat channel yet.** The lobby window can only carry chat for a joined or hosted room until the service gets a lobby channel (reserved relay kinds 20..33).
- **Eight rows, not nine.** The shared setup model caps a map's rows at eight (WSS-08 sourced from the skirmish
  dialog); the staging's ninth row is never shown. The retail LAN staging has nine.
- **One AI level.** Easy and hard are listed disabled; there is no AI difficulty yet.
- **Match options** (the options button) stay with the skirmish setup screen; the staging's button is disabled.
- **Ping needs an established link.** The joined endpoint can display its measured smoothed TCP RTT. Discovery-only games stay `?`; the lobby does not open probing connections.
- **The profile** name and colour are stored by the standalone mode (network name, lobby colour); the last game name is not kept by this screen.
- **The connect dialog** shown between Start and the battle load is not built.
- **Sort direction** of a repeated press is not traced; every press sorts ascending.
- **Direct-connect addresses** are kept for the session only.


## Multiplayer browser LAN menu chat

The LAN tab inside the multiplayer browser opens the existing LAN discovery source on demand.
Its chat window and player list use UDP broadcast on the existing discovery port, without an
Internet relay or an additional firewall rule. The separate skirmish LAN setup is unchanged.
The socket closes when the player switches to Online or closes the browser. Peers remove the
old presence after the existing five-second expiry; selecting LAN again announces a fresh presence.
Only players browsing LAN appear in the menu list. Hosting/joining advertises the existing
room presence instead; menu chat is ignored while staging, and leaving the room returns to menu chat.

Menu lines have a 128-byte UTF-8 bound, display names a 20-byte bound, and a one-second spacing
per sender on send. Receivers allow 250 ms of network/frame-pump jitter (750 ms minimum arrival
spacing) while still dropping floods. Controls and directional formatting are removed. Refused
local sends keep the draft and do not add a false local echo. Sender accounting and received queues
retain the discovery directory's existing caps and expiry; the screen keeps its bounded chat log.
The existing lobby/game datagram scopes are unchanged. UDP remains
best effort and subnet-local; menus do not promise message delivery or persistent history.

## Galactic Conquest room rows (rule LLB-18)

| Rule | What it does | Evidence |
|---|---|---|
| LLB-18 | **Galactic Conquest room (project rules, not retail: retail has no campaign room).** The room has one row per faction of the selected campaign, drawn on the dialog's own player rows. When the dialog has fewer rows than the campaign has factions (a mod's dialog may author four), neutral rows are dropped and the rows are chosen players first, then the rows a player could still take, then AI rows, each in campaign order, so a player's row is never the cut one; when the rows, neutral ones included, fit, the campaign order is unchanged. The Advanced dialog's difficulty list holds only the entries the campaign's own AI player types map Easy, Normal and Hard to (the AI control types of the factions that are never a player; a multiplayer entry with none uses the Basic_AI of its playable factions, which must all carry the entry because the host may leave any of them to the AI; an entry mapped to two levels is left out), shown under the stock AI captions; a room starts at the Normal entry (else the middle one the campaign has) and the host's staging refuses any other with the list in the message. A campaign tab with no campaign behind it is left out and the other one selected (retail lists only the definitions whose `Is_Multiplayer` matches the requested mode, WGP-65, so it never shows an empty list; the Multiplayer and Co-op tab pair is ours). A co-op row title leads with its faction. | project rule; WGP-65 (staging list filter) |
| LLB-19 | **Rows for every playable faction (owner decision, GC with more than two human factions).** The room shows a row for every playable faction of the chosen campaign, and a new room plans only the host's row: every other playable faction starts as an AI faction. A player claims a row to make it a human side (the human sides are bounded by the campaign's playable factions and by `galactic_max_human_sides`, eight; humans in total by `galactic_max_human_seats`, eight). A newcomer is seated on a planned row nobody holds, else it claims the first playable AI faction, else it shares the planned row with the fewest seats (a co-op seat); a co-op campaign always seats it beside the host. A guest picking another free faction from its own faction list moves the seat the same way. A seat that leaves gives the row back to the AI when nobody else holds it, and every seat's side follows the planned rows in faction order. | project rule |
| LLB-20 | **Acceptances survive edits (owner order 2026-12-24, DEV-59).** A claim or a release that moves another seat's side withdraws nobody's acceptance, nor does any other faction, row, AI or option change; another campaign, a saved game and cheats switched on withdraw every guest's (see Ready in [the lobby design](../net-online-lobby.md)). With every faction held by one human, a further seat has no free faction: it is seated as a co-op seat, and Ready and Start refuse it with the human seat limit named. | project rule |
| LLB-21 | **Rows beyond the dialog.** When the dialog has fewer rows than the campaign has seatable factions (a mod's dialog; retail's nine fit eight human sides and an AI faction), the last dialog row is not drawn as a faction but as one disabled line, "+N AI factions" (or "+N more factions" when a planned player's row is among the hidden ones). Players come first. The room never plans more human rows than the dialog can draw, with that last row kept for the line (`galactic_lobby_human_row_limit`: nine drawn factions on four dialog rows allow three human rows): the host hands its dialog's row count to the room, a claim of a faction that would plan one more is refused with a message that names the window's row count, the faction list of a guest offers no such faction, and a newcomer after the last claimable row shares a drawn row (a co-op seat) instead of sitting on a hidden one. | project rule |
| LLB-22 | **A campaign room opens at the seat limit, eight, and starts with the humans present (legacy EAWR-8130) (legacy EAWR-8820).** There is no "Human players" choice and nobody decides player slots in advance (owner, 2026-11-28). The transport is always the seat limit (`galactic_lobby_room_capacity`, a fixed eight, not taken from the largest skirmish map); admission is bounded by `galactic_lobby_max_humans`: eight for every campaign, multiplayer (versus) or co-op, whatever its faction count or the dialog's rows (legacy EAWR-8853); a co-op room used to hold only the rows its campaign left free, five on stock data). The campaign's playable factions bound the human SIDES, not the humans: a joiner past the last free faction shares a side as a co-op seat. Connections are staged like a skirmish room's: a player joining takes the lowest free connection, and a further joiner is refused when the room is full. Start is enabled when every PRESENT seat is linked and ready (at least two humans); rows nobody claimed stay AI, and a leaver gives the row back. Start passes the mask of the seats present to the transport (`mesh_complete`, `lock_roster`), the roster freezes after the campaign preparation, just before the setup is published (not at Start, so a cancelled or refused preparation returns to staging; the setup needs the staged mesh open between every pair), and the host refuses new joiners while the start prepares (`hold_staging_joins`). A LAN room list shows what the selected campaign admits (eight seats for every campaign, versus or co-op, `N (NP)/8`: only humans fill it, a faction nobody holds stays open until Start, LLB-05); a LAN saved-game room lists and admits what the host's own picked campaign admits (`galactic_lobby_saved_room_humans`), never more than it lists. An online room is published at eight (`galactic_lobby_room_capacity`, which the relay publishes and requires) whatever campaign it opens on, lists N/8 and is full at it (`invitation_consumed`); picking another campaign never needs the room to be opened again (the "Open the room again to hold more" note is gone). Switching campaigns keeps the room and reseats guests (`galactic_lobby_reseat`); the host never needs to reopen it. A new room prefers the host's last picked campaign (`galactic_lobby_host_campaign`) while it remains hostable. | project rule |
