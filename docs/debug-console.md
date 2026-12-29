# Debug console transcript

The engine-free console runner accepts `sim_headless console --script <file> --out <file> [--ticks <n>]`.
It reads one command per line and writes one UTF-8 JSON object per nonempty command line, in input order.
The input and output paths must identify different files.

Each object contains:

| Field | Meaning |
| --- | --- |
| `input` | Original command line. |
| `output_keys` | Localisation keys for the result. |
| `output` | Text produced by the core runner. |
| `envelope` | Hex-encoded command envelope, empty for core commands. |
| `tick` | Applied simulation tick, or null when there is no active session. |
| `state_hash` | Resulting state hash, or null when there is no active session. |
| `requested_ticks` | The requested tick count, defaulting to zero. |

The core runner has no active game and does not advance a simulation. Its `tick` and `state_hash` fields are
therefore null; `requested_ticks` preserves the requested count for a session-backed runner, which does not exist
yet. Inside a game the console's battle and galactic verbs travel as session commands (see
[Galactic debug envelope and verb registry](#galactic-debug-envelope-and-verb-registry) and
[battle commands](debug-console-battle-commands.md)); the transcript runner does not run them.

## Console overlay, key and Options

The developer console is an overlay over the menus, a skirmish, the galaxy of a campaign and a battle inside a
campaign. It is **always available** (owner decision 2026-12-28): no setting switches it off.

| Item | Behaviour |
| --- | --- |
| Key | The physical key left of 1 and below Esc (`QuoteLeft`: a backtick on US layouts, a superscript 2 on AZERTY, `^` on German, a section sign on Nordic). It matches the physical keycode, so every layout works. The press is consumed and never lands in the input line. |
| Close | The key again, or Esc. Esc is consumed: it does not also open the game menu, and the menus that read Esc every frame see "not down" while the console is open and until the closing press is released. |
| Input line | Enter runs, Tab and Shift+Tab complete the word (cycling), Up and Down recall history, PageUp and PageDown scroll, Ctrl+L clears. While the line has focus the world takes no key. |
| The game | Keeps running (no pause). The mouse still reaches the world outside the panel, which covers the top 40% of the screen. |
| Output | A 500-line scrollback. Every command and output line is also written to `godot.log` with a `[console]` prefix. |
| History | The last 200 commands, in `console_history.txt` beside the settings file. |
| Cost | Nothing exists until the first open: no node, no per-frame callback, no history read. Closed, a key event costs one compare against the cached console key. |
| Multiplayer | Every command is refused unless the host allows cheats (the room's one switch; the console says so). With it on, a battle command of a campaign battle (`money`, `spawn`, `kill`, `heal`, `reveal`, `damage`, `ceasefire`, `victory`, `endbattle`, `remove`, `complete`, `recharge`, `instantbuild`) is sent as a debug command and executes on every peer on the same command tick, for a seat of a co-op side as well (a spawn belongs to the typing seat). "Sent to the battle" means only that the line was queued; a refusal the battle gives afterwards (cheats not permitted, a shape the session refuses) shows as "Not applied by the battle: <reason>". A multiplayer skirmish does the same for a command aimed at another player: it crosses the wire with the typist's order, every peer judges it against the agreed setup, and a refusal drops that one command and never ends the match. `money` goes to any player (the order is your own and names the recipient), and a faction word the battle does not know lists the factions it has. |

Commands in this slice are the local ones: `help`, `list`, `clear`, `history`, `fps`, `version`, `cheats`. `fps`
toggles the F3 performance overlay in a skirmish and in a campaign (the menus have none yet). `cheats` reports
"no active game" on a menu; the permission and marker state arrive with the cheat backbones.

Options > Controls has a **Console key** row (press a key to bind it), stored as the setting `key.CONSOLE_TOGGLE`,
never part of a replay or a hash. The key can only be one that types nothing into the console's own input line (a letter or a digit would close
the console every time it was typed) and that the game does not use: `QuoteLeft`, F1, F2, F7, F8, F10, F11, F12,
Pause, Scroll Lock or Print, and never the galactic build tray's key or a key another command holds (Insert, Delete
and End are camera keys, so they are not offered). An unusable stored key
falls back to the default.

A run started with `--eawr-debug-console=off` (DC-11) goes without the console: the key does nothing in that run.
`--eawr-debug-console=on` changes nothing. The mod launcher sends neither.

## Galactic debug envelope and verb registry

A galactic-conquest game carries every debug effect in one typed session payload, `DebugConsoleCommand {verb u16, version u8, args}`, session opcode 20. The wire carries numbers only (at most 256 argument bytes); names are resolved on the issuing machine. The permanent verb ids are in `docs/registries/console-verbs.json` (block 200-299 is galactic); an id is never reused.

| Verb | Name | Class | Args | Effect |
|---:|---|---|---|---|
| 200 | set_planet_owner | S | planet u64, owner u32 | gives a planet to a player |
| 201 | set_fleet_orbit | S | fleet u64, planet u64 | places a fleet in a planet's orbit at once |
| 202 | money | S | player u32, amount i64 | adds whole credits to a faction (negative removes); journaled as native effect 24 |
| 203 | spawn | S | player u32, planet u64, type u64, count u8 | creates 1 to 50 objects of a type at a planet's orbit (direct placement); one native effect 24 entry per object |
| 204 | kill | S | object u64 | removes a fleet or object with no battle death (the script removal, native effect 23) |
| 205 | tech | S | player u32, level i64 | sets a faction's tech level, clamped to its maximum (WGEP-42; the story technology write, native effect 12) |
| 208 | instant_build | S | player u32, mode u8 (0 off, 1 on, 2 flip) | the console's `instantbuild`: a standing switch of the issuer's own faction (any other player is refused). While it is on, the front of both queues on each of its planets is made due at the start of every production service, so one entry per queue finishes each tick through the normal rules; journaled as native effect 24 with the resulting state. It rests while no human controls the faction and does not reach into battles |

Classes: S is a simulation cheat; P is single-player only and is refused whenever more than one human seat exists.

Gates, identical in admission, the session and the replay: the session must permit debug commands, the verb must be known, the version supported and the arguments the exact length. Permission is derived, never stored: the agreed lobby switch (`debug_commands`), or a local single-human campaign. A networked session needs the agreed switch.

Marking: the first applied envelope sets the "debug used" latch (first tick, count, last verb). The latch is absent from state, hash and save while unused. Once used it is hashed, saved in optional checkpoint section 23 (`debug-console`, version 2 while a faction holds the instant build switch, which is then hashed as well), shown as a CHEATS marker on the galactic top bar and on the save's row in the Load list, and the victory screen says that cheats were used.

A multiplayer game whose host allowed cheats counts as cheated from its start (legacy EAWR-8374). Its agreed setup says so and is part of every save, so this needs no section of its own: the galactic map and every battle show "Cheats allowed" to all players until a cheat is used (then CHEATS), the save's row in the Load list carries the marker, the battle results and the score screen say that cheats were allowed, and `cheats` answers that the game is marked. Single player shows nothing until a cheat is used. The rule is `cheat_notice` (`include/eawr/presentation/ui/cheat_notice.hpp`).

## Debug ID viewer (legacy EAWR-10014)

Testers and modders hover an object to read the id the console takes (`kill <id>`, `selected`, `spawn ... <planet>`). Owner request 12-09; retail has no such viewer, so this is our own tool. It is **off by default** (owner, 12-10) and is switched in the console only: `debug_ids on`, `debug_ids off`, or `debug_ids` to flip it. There is no option and no saved setting: no settings file or save holds it. The galaxy map and each battle have their own switch, and every new battle and every started game begins with it off.

- Gate (`DebugIdContext`, `include/eawr/presentation/console/debug_ids.hpp`): `debug_ids` switched on, the agreed setup permitting debug commands (a single-human game, or a multiplayer room whose host allowed cheats), a live session that takes console commands (never a replay, a watched battle or a loading screen), and an object the local player can see. Any missing condition shows nothing. The command itself is refused where debug commands are not permitted.
- Hardpoint markers and shield and hull bars over a hovered ship are not part of this viewer: they are retail's own hover display (docs/behaviour/foc-battle-world-ui.md, WU-16 and WU-30) and do not depend on the switch.
- Text: `#<id> <name> (<faction>)`; an empty name or faction leaves out its words.
- Galaxy: a hovered discovered planet adds the line to the planet panel (the name `spawn ... planet` takes, the observed owner faction); a hovered fleet stack icon adds one line per fleet its observer cards name, up to six, then `+N more`. A card that names no fleet (count-only knowledge) adds nothing.
- Battle: a small label at the pointer names the hovered unit or structure with the id of the console's `selected` and `kill` (the squadron for a craft). It uses the same fog-filtered pick list as the unit encyclopedia, so an unseen unit names nothing.
- Ctrl+Shift+C while an object is hovered copies the bare id to the clipboard, only while the viewer shows it (a chord pressed over nothing does nothing). It is a key press, never a mouse click: a battle ctrl+click on an own unit is retail's select-all-of-this-type-on-screen and stays that. No default chord of the keyboard map (docs/ui/keyboard-map.md) has two modifiers, so Ctrl+Shift+C answers nothing else; the same chord works on the galaxy and in battle.
- Presentation only: no command, hash, replay or save changes.
