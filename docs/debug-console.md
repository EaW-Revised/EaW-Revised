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
therefore null; `requested_ticks` preserves the requested count for later session-backed runners. Battle and
galactic integrations will provide a session, advance it, and report its actual tick and hash.

## Console overlay, key and Options

The developer console is an overlay over the menus, a skirmish, the galaxy of a campaign and a battle inside a
campaign. It is **on by default** (owner decision, until 1.0).

| Item | Behaviour |
| --- | --- |
| Key | The physical key left of 1 and below Esc (`QuoteLeft`: a backtick on US layouts, a superscript 2 on AZERTY, `^` on German, a section sign on Nordic). It matches the physical keycode, so every layout works. The press is consumed and never lands in the input line. |
| Close | The key again, or Esc. Esc is consumed: it does not also open the game menu, and the menus that read Esc every frame see "not down" while the console is open and until the closing press is released. |
| Input line | Enter runs, Tab and Shift+Tab complete the word (cycling), Up and Down recall history, PageUp and PageDown scroll, Ctrl+L clears. While the line has focus the world takes no key. |
| The game | Keeps running (no pause). The mouse still reaches the world outside the panel, which covers the top 40% of the screen. |
| Output | A 500-line scrollback. Every command and output line is also written to `godot.log` with a `[console]` prefix. |
| History | The last 200 commands, in `console_history.txt` beside the settings file. |
| Cost | Nothing exists until the first open: no node, no per-frame callback, no history read. Closed, a key event costs one compare against the cached console key. |
| Multiplayer | Every command is refused unless the host allows cheats. |

Commands in this slice are the local ones: `help`, `list`, `clear`, `history`, `fps`, `version`, `cheats`. `fps`
toggles the F3 performance overlay in a skirmish and in a campaign (the menus have none yet). `cheats` reports
"no active game" on a menu; the permission and marker state arrive with the cheat backbones.

Options > Controls has a **Console key** row (press a key to bind it) and Options > Tweaks has **Developer
console**. Both are settings (`key.CONSOLE_TOGGLE`, `gameplay.developer_console`), never part of a replay or a
hash. The key can only be one that types nothing into the console's own input line (a letter or a digit would close
the console every time it was typed) and that the game does not use: `QuoteLeft`, F1, F2, F7, F8, F10, F11, F12,
Pause, Scroll Lock or Print, and never the galactic build tray's key or a key another command holds (Insert, Delete
and End are camera keys, so they are not offered). An unusable stored key
falls back to the default.
