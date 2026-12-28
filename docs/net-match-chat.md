# Match chat service (in-game chat, session level)

Owner GO 12-02. This page covers the service only (`include/eawr/net/match_chat.hpp`, `src/net/match_chat.cpp`); the chat box, channel chip and roster are separate presentation work. Lobby chat (kinds 74/75, `lobby_session.hpp`) is unchanged.

## Behaviour row

Retail MP-20 (`docs/behaviour/walks/multiplayer.md`): chat is a received **non-scheduled** event, handled during network service and never in the scheduled gameplay input. Ours matches that by construction: chat frames are an out-of-sim message kind on the authenticated per-peer stream, outside `SealedBatch`, so they never enter `SeatInput`, the command journal, replays, saves or any state hash. `net_match_chat_contracts` runs the same lockstep match with and without chat traffic and compares hashes and executed inputs.

## Model

- **One service per match**, owned above the session. A galaxy -> child battle -> galaxy sequence is a new `LockstepSession` over the same peers each time; the service keeps its sequence, log and history and is re-bound to the new transport (`bind`/`unbind`). A guest calls `request_catch_up()` after re-binding.
- **Host-ordered broadcast.** A guest sends a request to the host. The host validates it, assigns a match-wide sequence number (from 1) and sends the line to every other peer: players and bystanders. The host's own posts take the same path. Per-peer streams are reliable and ordered but not ordered across senders (`transport.hpp:43`), so the host stamp is the single order.
- **Message** = `{sequence, sender seat, channel ALL|ALLIES, text}`. The sender is the transport peer index = match seat; the wire carries no role.
- **ALLIES is a tag.** Owner 12-02: privacy is presentation only, no per-link routing and no encryption. Every peer receives every line; `visible_to(message, viewer)` decides display with the alliance source the HUD already uses (`players_allied` in skirmish, `ControlRelation` in GC), supplied through `set_alliance`. A bystander never sees ALLIES and may send ALL only (shown `[Spec]` by the UI); the host refuses ALLIES from a bystander and does not relay it. This is courtesy privacy, not a security boundary: every peer holds the data.
- **Recovery.** The host keeps a bounded history. A peer that sees a live line past its next expected sequence, or calls `request_catch_up()`, sends `fetch(first_missing)`; the host answers with the retained lines from that sequence, flagged as replay. A replay that starts after the gap means the host history no longer holds it: the peer counts those lines in `lost_lines()` (for a presentation notice) and continues. History is not persisted and is not part of saves.
- **Wire** (little-endian, kinds 104..106 after the lobby range): `104 request: channel:u8, len:u16, text`; `105 line: sequence:u64, sender:u32, channel:u8 (bit 7 = replay), len:u16, text`; `106 fetch: first_missing:u64`. Text is canonical UTF-8: no control characters, no leading or trailing space. Malformed or unauthorised frames are dropped and counted in `refused_requests()`; they never end the match.

## Pings (legacy EAWR-9382)

`include/eawr/net/match_ping.hpp` sends the galaxy pings, the spectators' battle pings and the sender of a battle beacon over the same transport, next to the chat: `108 request: target:u8, object:u64, point:3 x f32`; `109 notification: sequence:u64, sender:u32`, then the same payload. The peer that orders the chat orders the pings too, also after it changes. It sends a ping only to the sender's allies, or, for a spectator's, to the other spectators. Each sender has the chat's limit of 4 per 2 s, checked again by the peer that orders the pings; what is over it is dropped. A beacon belongs to the sender whose message has the same player and the same x and y. A ping is not repeated: one sent to a peer that no longer answers, or not yet in charge, is lost. Like chat, a ping is outside `SealedBatch`, replays, saves and every state hash, a bad frame is dropped and counted, and a setup that is still running ignores it.

## Limits (our choices, not retail values)

| Constant | Value | Why |
|---|---|---|
| `match_chat_max_characters` | 128 | the lobby chat and the online client already use 128 (design sec 3) |
| `match_chat_max_bytes` | 512 | 4 bytes per UTF-8 character: bounds the frame |
| `match_chat_history_limit` | 128 | same bound as the lobby's `chat_history` |
| `match_chat_messages_per_window` / `match_chat_window_ms` | 4 per 2000 ms per sender | the staging floor (`LobbyLimits`) |

Pair queues are bounded (8 MiB / 4096 frames per pair; receive overflow closes the link). A chat frame is at most about 530 bytes and a sender is held to 4 per 2 s, plus 4 fetches per 2 s answered with at most 128 lines, so one burst cannot fill a queue. Sustained traffic can accumulate on a stalled pair alongside lockstep traffic; inbound work per pump is bounded by the lockstep session. Over-limit input is dropped with a result for a local notice (`ChatPostResult`) and never disconnects anyone. A send that fails on one pair (full or closed) drops that line for that peer only; the peer can recover it from the history. Wiring should retry `request_catch_up()` periodically while a gap remains, including in a quiet room.

## Wiring

`net::MatchChatHub` (`include/eawr/net/match_chat_hub.hpp`) is the wiring the reviews asked for; see `docs/ui/mp-chat-window.md`. It chains into the session handler (`LockstepSession::chain_message_handler`), owns the alliance as a table the driver refreshes, refuses chat from departed seats, keeps one monotonic clock across handoffs and retries `request_catch_up()` every 5 s.

The skirmish driver builds the table from the running session's player rows (team and neutral flag, the rows `players_allied` reads) and rebuilds it whenever the snapshot moves; until the first snapshot nobody is an ally. Two seats on one PlayerId are one player sharing units, so `players_allied` treats them as allied and chat follows that battle relation.

## Not in this service

Chat box, channel chip, line lifetime, colours, mute: presentation PRs. The chat box, the message window and the driver wiring are `docs/ui/mp-chat-window.md`.
