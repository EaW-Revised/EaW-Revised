# EAWR.exe: the first-run launcher (Windows)

`EAWR.exe` (target `eawr_launcher`) is the file a player double-clicks. It is a small native GUI program:
no console window, no Python, the C++ runtime linked statically and only system DLLs imported, so a clean PC
needs no redistributable. It never elevates (`asInvoker`), never changes firewall rules and never writes into
the game folder.

## Package layout it expects

```text
EAWR.exe
godot\Godot_v4.7.2-stable_win64.exe     the Godot 4.7.2 GUI runtime (never the console companion)
project\project.godot ...               the viewer project with its extension
```

`--godot <exe>` and `--project <folder>` override the two relative paths (`EAWR_GODOT_EXECUTABLE` too). Without
`godot\...exe` it also looks beside the launcher (the parent folder and other `Godot_v4.7.2-stable*.exe` names are
not searched). The packaging side (`tools/release/package_release.py`) puts the files there.

### Engine check (we only run our patched Godot)

Before every start the launcher hashes the engine it is about to run (SHA-256, 1 MiB chunks, once per launch) and
compares it with `godot_sha256` in `runtime.json` next to `EAWR.exe`. A `--godot` / `EAWR_GODOT_EXECUTABLE`
override is checked the same way. Without an override, the first candidate (`godot\` then the launcher folder)
whose hash matches wins; if none matches, the first existing candidate still starts, flagged.

| Engine | `launcher.log` | Viewer command line |
|---|---|---|
| hash equals `godot_sha256` | nothing | no flag |
| hash differs | `EAWR-ENGINE-UNPATCHED: <exe> has SHA-256 <actual>, runtime.json records <expected>; starting anyway, flagged` | `--eawr-engine-unverified` |
| `runtime.json` or its hash missing/unreadable/malformed | same line with `(none: ...)` as the expected hash | `--eawr-engine-unverified` |
| engine file unreadable | same line with `(unreadable)` as the actual hash | `--eawr-engine-unverified` |

The check never stops play. The viewer reads `--eawr-engine-unverified`: it shows a red UNPATCHED ENGINE warning, and
test/gate runs exit with code 7.

### One engine path per user (Windows)

Windows remembers a firewall answer per executable path, and every version has its engine in its own folder. So the game is
started from one copy per Windows user, `%LOCALAPPDATA%\EaW Revised\engine\EAWR Engine.exe` (`src/engine_home.hpp`), and a
player who plays on a LAN or online is asked once instead of after every update. Before each game start the launcher compares
the copy's SHA-256 with `runtime.json` (cached like the engine check). When it differs, the packaged engine is copied beside it,
hashed, and moved over it in one step; it is the same file byte for byte. If anything fails, for example while a game of another
version still runs from the old copy, the version's own engine starts the game, with one line in `launcher.log`:
`game engine: this version's own, not the shared copy: <reason>`. The same happens when Windows refuses to start the copy, for
example because security software blocks programs in that folder; the copy is then not tried again until the launcher is
started anew. An unverified engine and one named with `--godot` are never copied, and a start with `--project` uses the
version's own engine. Revised Launcher itself runs from the version's folder. The viewer finds `Revised\` and `shader-runtime\` through
its project folder then. The uninstaller removes the copy. Linux and macOS are unchanged.

## What it does

1. **Finds Forces of Corruption**, in this order: `--game-root` / `EAWR_EAW_GAME_ROOT` (an explicit folder is
   never replaced by a search and never overwrites the saved choice), the choice saved by an earlier run (revalidated every run), then Steam (HKCU
   `SteamPath` and HKLM `InstallPath`, `libraryfolders.vdf` in the modern and the pre-2021 format,
   `appmanifest_32470.acf` (Gold Pack), any folder under `steamapps\common`), then GOG
   (`HKLM\SOFTWARE\GOG.com\Games` and the Galaxy / installer uninstall records, 32- and 64-bit views). A folder
   counts when `GameData\Data`, `corruption\Data` and `corruption\StarWarsG.exe` exist (names matched ignoring
   case, as `tools/release/demo.py` does); picking `corruption` or `GameData` selects their parent, and GOG-style
   wrapper folders are looked into one level down. One install is used silently. Several, or none, open a picker
   (a task dialog with one command link per install and a Browse button, then the system folder picker).
   `--choose-game`, or Shift held at startup, asks even when a choice is saved.
2. **Starts Godot hidden**: `Godot_v4.7.2-stable_win64.exe --path project -- --eawr-game-root <root>
   --eawr-front-end [--eawr-allow-unknown-build] --eawr-report <report>` from the launcher's folder with
   `CREATE_NO_WINDOW`. Fonts are extracted by the viewer itself, so no `--eawr-font-cache` is passed;
   `--allow-unknown-build` is forwarded as `--eawr-allow-unknown-build`. The project's default is the Separate render thread;
   `--no-fog` (or a mod profile's `launch.no_fog`) is forwarded as `--eawr-no-fog`, "Fog of war: off", an owner convenience
   that is not retail and is refused in multiplayer. A mod profile's `launch.render_driver` of `"d3d12"` (the Revised Launcher's "Rendering engine: Direct3D 12") adds Godot's `--rendering-driver d3d12` right after `--path`, before `--` (Windows only; a `--rendering-driver` typed after `--` never reaches the engine). Direct3D 12 needs Windows 10 or newer and a card with feature level 12_0; the first start with it is slower while the graphics cache is built. Anything after `--` (and unknown
   options) goes to the viewer, `--godot-quit-after <n>` becomes Godot's `--quit-after`. To record frame diagnostics on your
   own settings from the Revised Launcher window, start it from a shortcut `"<kit folder>\EAWR.exe" --mods -- --eawr-frame-diag` (optionally
   `--eawr-frame-diag-csv <path>`; the `Revised Launcher.exe` stub takes no arguments, and without `--mods` EAWR.exe starts the game directly): EAWR.exe forwards the arguments after `--` to every game it starts, and these two
   switches keep the start a player start (saved settings apply). `--eawr-frame-diag-calibrate` does not: it stalls the render
   thread and stays an evidence run.
3. **Explains failures**: a missing game, a bad folder, a missing runtime or project, a runtime that will not
   start, or Godot exiting with an error within a minute of starting opens a dialog with the reason (the
   viewer's own text from its `--eawr-report` file when it wrote one), a crash code in plain words, what to send us and
   the buttons below. `--no-dialogs` sends the text with the log paths to stderr and never opens a window.

### The error dialog's buttons

`error_report` (portable) makes the texts, the choices and the zip; each system shows them its own way. A button does its
work, the dialog says what happened and stays until OK. A log that does not exist gets no button.

| Button | What it does |
|---|---|
| Save a report zip | `EAWR-report-<UTC time>.zip` on the desktop (else beside `launcher.log`; `EAWR_REPORT_FOLDER` names another folder): `error-details.txt`, `launcher.log`, `godot.log`, and the `crash-report.txt` and `crash-*.dmp` this start wrote |
| Copy details | the problem, the exit code and its meaning, the game and Revised Launcher versions, the log paths and the last 30 log lines |
| Open log folder | the file manager with the log selected where it can |
| Open game log, Open launcher.log | the program set for `.log` files |

When the `godot.log` of a failed start says that Direct3D 12, Vulkan or OpenGL could not start, the dialog also tells the player to
update the graphics driver.

Nothing is sent by itself. In the copied text and in the zip's texts (`error-details.txt`, the logs, `crash-report.txt`) the user's
home folder is `<home>` (also in Windows' short form, `C:\Users\<SHORT~1>`), the user name by itself is `<user>` (not inside a
longer word), and values behind words such as token or password are `<removed>`. A crash dump is copied as it is, so it can hold
the user name and parts of the game's memory; the dialog says so.

| System | Dialog |
|---|---|
| Windows | one task dialog with all buttons (a plain message box with the log paths when Windows has no task dialogs) |
| Linux with zenity | one dialog with all buttons; it closes and comes back after each one |
| Linux with kdialog | OK and "Logs and report...", which opens the list of choices |
| macOS | OK and "Logs and Report...", which opens the list of choices |

Linux copies through `wl-copy`, `xclip` or `xsel`; without one the dialog says it could not copy.

Exit codes: 0 played, 2 error, 3 cancelled in the picker, anything else is Godot's own code.

## Files

Godot's user-data folder for the viewer, `%APPDATA%\Godot\app_userdata\EAWR Viewer` (the folder the viewer's
`user://` uses; its name is the project's `config/name`, checked by `launcher_smoke`). `--user-data <folder>`
overrides it for tests. The launcher keeps its own files in the `launcher\` subfolder:

| File | Content |
|---|---|
| `launcher\launcher.json` | the saved game folder |
| `launcher\launcher.log` | what the launcher found and did (trimmed past 1 MiB) |
| `launcher\front-end-report.json` | the viewer's report of the last start (deleted before each start) |
| `launcher\front-end-report.campaign-failure.json` | the report of the last campaign that stopped with an error and returned to the menu; not deleted, so its file time says which run it is from |

The viewer's own `logs\godot.log` is offered in the error dialogs.

## Layout of the code

`launcher_flow` holds the steps behind `Ui`, `RegistryReader` and `ProcessRunner` interfaces, so the tests run
them with fakes; `install_discovery` (VDF/registry search and validation), `launch_plan` (command line and
quoting) and `launcher_state` (saved choice) are portable standard C++; `win_*.cpp` are the registry, process,
dialog and entry-point layers. The JSON and KeyValues parsers, the UTF-8 and case-insensitive path helpers and the
`libraryfolders.vdf` reader live in `src/mods/steam` (shared with the mod core); the launcher compiles those
sources itself with its static C runtime instead of linking `eawr_mods`, and `src/text_formats.hpp` and
`src/paths.hpp` keep the launcher's names for them.

**Helper role (Windows).** The game starts `EAWR.exe` a second time as the process that translates shaders, and again as the one that
plays a film with the game's own library ([SHP-10 to SHP-15](../../docs/behaviour/shader-helper.md)). `helper_role.cpp` decides it in
the first statement of `wWinMain`, and such a start never becomes the launcher. The launcher passes its own file as
`--eawr-helper-program`. Nothing of the launcher may run in a static object, because those come first, and advapi32, ole32, shell32 and
user32 are loaded at their first use.

## Tests

- `launcher_core_contracts` (`launcher_tests`): discovery against VDF and registry fixtures, Unicode
  and space paths, validation, the saved choice, the Godot command line round-trip and the whole flow with a
  fake UI and process runner. The parser cases run in `mods_contracts` (`tests/mods`).
- `launcher_smoke`: the built exe against `launcher_fake_godot` (records its argv and whether it has a console
  window): front-end arguments, hidden start, saved choice, readable errors; and checks on the exe itself (GUI
  subsystem, imports system DLLs only, `asInvoker` manifest).
- `launcher_ui_smoke`: the real dialogs, clicked on a private desktop (`tools/rig/private_desktop.py`).

Fixtures are empty folders and made-up bytes; no retail data.

The Separate render thread is the only mode (owner decision 11-28) (legacy EAWR-5255). `--safe-render-thread` and `--render-thread <mode>` from an old shortcut are ignored with one log line, a saved `video.render_thread` and a mod profile's `launch.render_thread` are not read, and the launcher never passes `--render-thread` to Godot.

The launcher reads one saved viewer choice itself, `video.depth_prepass`, from Godot's `user://eawr-settings.cfg`. For the bundled project this is `%APPDATA%\Godot\app_userdata\EAWR Viewer\eawr-settings.cfg` on Windows, or `$XDG_DATA_HOME/godot/app_userdata/EAWR Viewer/eawr-settings.cfg` on Linux (defaulting to `~/.local/share` for `$XDG_DATA_HOME`). It reads that same file even when `--user-data` puts its own state and logs elsewhere. An explicit `--eawr-settings-file` forwarded to the viewer selects the same settings file for startup. Relative overrides resolve from the launcher folder, matching Godot's working directory; an empty final override restores the default user:// file.

With a bundled manager, `EAWR.exe --mods` starts Revised Launcher and passes
`--eawr-launch-loop <user-data>/launcher/next-action.json`. The launcher never tells the game where to open:
the game and the manager each keep only their own window place. A successful child exit
may request `{"action":"launch-profile","profile":"<id>"}`. The game never asks for the manager: mods are
managed only in the manager, never from inside the game. The launcher consumes the request before starting
the next process and clears stale requests before every start. Missing or invalid
requests end the launcher normally; nonzero child exits retain their exit code.
If an old request cannot be deleted, startup stops with a readable error, including
on a plain EAWR start, so a stale request can never trigger a later launch.
More than 16 immediate restart requests stop with an error; a game session lasting
at least 60 seconds resets that guard.

Profile launches use `mods/profiles/<id>.json` under the launcher user-data folder,
pass `--eawr-mod-profile` to the game. The launcher remembers `last_profile` in
`launcher/launcher.json`; a plain EAWR start keeps its existing front-end behaviour.
The engine remains responsible for loading and validating the full profile.

`--user-data` is not yet supported together with `--mods`: the manager currently
starts the profile service with its default user-data folder. Use the default
folder for manager launches until the manager forwards this option to the service.

Manager-equipped kits include `Revised Launcher.exe`, a native GUI program with a static C runtime.
Double-click it to start `EAWR.exe --mods` from the stub's own folder without a console.
Run `"Revised Launcher.exe" --create-shortcut` to create an **Revised Launcher** desktop shortcut pointing
at the stub. It checks for an incomplete kit and asks before replacing an existing shortcut,
with **No** selected by default. The start executable keeps working when the kit moves;
recreate the desktop shortcut after moving the kit. No script host is required.

The optional `"arguments":["--eawr-audio","off"]` field on `launch-profile` adds individual game arguments
after `--` for this player start only. Omit it or send `[]` for the usual launch. The supervisor never saves
the list and ignores it on non-player starts. It rejects evidence switches, control characters, non-string
entries and lists exceeding 64 strings, 2048 UTF-8 bytes per string or 8192 bytes in total.

A `launch-profile` request may carry `"debug_console":true` or `false`, the manager's own "Debug console" switch
(not a profile option). EAWR passes it to the game as `--eawr-debug-console=on` or `=off`; without the member
nothing is passed. Off makes the [console](../../docs/debug-console.md) unavailable for that run, on changes
nothing (the console is always available). The current manager sends neither. An extra instance, which starts without a request, takes the same argument on its
command line, as does any start by hand (`EAWR.exe -- --eawr-debug-console=off`).

### Stay-open launch contract

EAWR passes `--eawr-launch-loop-stay-open <user-data>/launcher/game-running.json`
to the manager alongside `--eawr-launch-loop`. A manager that supports this
contract atomically writes `{"action":"launch-profile","profile":"<id>","stay_open":true}`
to the request path and stays open. It should disable further launches while the
request is pending or a game is running. EAWR consumes the request, starts the
game, and atomically publishes `{"profile":"<id>","pid":<game process id>,"process_start_time":"<creation time>"}`
at the supplied state path. The manager can use the profile ID to block edits
to the active profile and the PID to recognize a stale file after a crash. The
file is removed when the game exits; if EAWR is forcibly terminated, the file
can remain. At startup EAWR removes a state whose process is known to have exited.
The optional `process_start_time` is the Windows process creation time as a decimal
string of 100-nanosecond FILETIME ticks; when available, EAWR compares it to
the live process to detect PID reuse. Older files without it remain valid, and
unreadable, malformed, or indeterminate states are left in place. Before making a request, the manager removes any old `launch-result.json` in the
same directory, blocks edits to that profile and disables further launches. It
keeps that pending lock while waiting for either the running-state file or a
new result, including the interval between request consumption and publication.
When the game exits or a request fails, EAWR atomically writes
`launch-result.json` as `{"profile":"<id>","status":"finished"|"failed","exit_code":0}`;
the exit code is the game exit code when available and zero for a failed start
or invalid request. A malformed profile ID is reported as an empty string.
The result completes the pending request even if the game exits too quickly for
the manager to observe the running state. Other applications
can still edit the profile while the game starts, so the manager must lock edits
before submitting the request and keep them locked until completion.
Requests without `stay_open: true` retain the exit-then-launch behavior for
older managers. The manager must write requests atomically, and should not
submit another request until the current game has exited.

## Several game instances (contract v2) (legacy EAWR-5619)

`EAWR.exe --instance <n|auto> [--profile <id>]` runs one more game next to the first. The single-slot files above
are the contract for **instance 1**, which is unchanged: no `--instance`, or `--instance 1`, behaves exactly as
before (same folders, same files, no extra game flags). Instances 2 to 8 (`kMaxInstanceId`; the manager's own cap
is lower, owner decision: 4) get a folder of their own and a redirected `APPDATA`.

```text
<user-data>\instances\<n>\
  launcher\   next-action.json, game-running.json, launch-result.json, front-end-report.json, launcher.log
  appdata\    Godot\app_userdata\EAWR Viewer\   the game's user:// (APPDATA of the game process)
  .claim       {"pid":<EAWR.exe>,"process_start_time":"<FILETIME ticks>"}  who owns the slot
```

- `--instance auto` takes the lowest free id from 2 (gaps are reused). The claim is created with an exclusive
  publish (a complete file appears or nothing), so two EAWR.exe started at the same moment get different ids.
  A claim is stale when its process is gone, the PID now belongs to a process with another creation time, or the
  file is empty or corrupt; the next start of that id reuses the slot and logs "reused a stale slot claim" once.
  A live owner refuses a second start of the same id with a readable message. The claim is removed when EAWR.exe
  exits (a killed EAWR.exe leaves it; it is stale by then).
- Only the game child gets `APPDATA=<instances\<n>\appdata>`; the rest of its environment is the inherited one
  unchanged, and the manager (`--mods`) never gets it. EAWR.exe itself keeps reading the real folder.
- Request, state, report and result files are only ever read, written or removed in the folder of the caller's own
  instance. A second EAWR.exe (or a second launcher window with `--mods --instance <n>`) no longer clears the first
  one's `next-action.json` or `front-end-report.json`.
- On the first start of an id, `eawr-settings.cfg` and `eawr-profile.cfg` are copied from the first instance's
  `user://` folder (nothing else): `video.windowed` is forced to 1, and the lobby name becomes `"<name> #n"`
  (`player.network_name`, else `player.name`, else `Player`; cut so the whole name stays within 32 characters).
  Files that already exist are never overwritten; a missing primary file is replaced by a minimal one.
- Shared with the first instance, by flags: saves (`--eawr-save-dir <primary user://>\saves`), the font cache
  (`--eawr-font-cache <primary user://>\fonts`), the mod digest cache
  (`--eawr-digest-cache <primary user://>\mods\cache\content`), a mod's prepared shaders
  (`--eawr-shader-store <primary user://>`, for its `translated-shaders` and `translated-shaders-attempts`) and the mod profile (`--eawr-mod-profile`, full path under the
  first instance's `mods\profiles`; `launcher.json` and the profiles stay in the first instance's folder).
  Per instance: logs, replays, LAN desync dumps, the engine's shader cache.
- The LAN game port of instance n is `47624 + 2*(n-1)` (47624, 47626, ...); EAWR.exe passes it as
  `--eawr-lan-game-port <port>` and records it as `host_port` in `game-running.json`. 47625 stays LAN discovery.
  Joiners on one PC type `127.0.0.1:<port>`. (The viewer accepts the flag in real play in a separate change.)
- `--profile <id>` selects `mods\profiles\<id>.json` before the first start (same checks as a manager request) and
  starts the game directly, with no manager; it cannot be combined with `--mods`. A missing or invalid profile
  stops with a readable error and starts nothing.
- An extra instance without `--mods` plays one game and exits with the game's exit code. While it runs it
  publishes `game-running.json` in its folder, `{"profile":"<id or empty>","pid":N,"process_start_time":"...",
  "instance":n,"host_port":P}`, and when the game ends it removes that file and writes `launch-result.json`
  (`{"profile":...,"status":"finished"|"failed","exit_code":N,"instance":n}`). The additive `instance` and
  `host_port` fields also appear in the files of a manager (`--mods --instance <n>`) that starts games.
  Instance 1 files keep their v1 shape.
- `--instance` outside 1 to 8 (0, -3, abc, 99) is a command-line error (exit 2).

Tests: `launcher_core_contracts` (id parsing, paths, ports, environment block, seeding, claims including stale and
PID reuse, concurrent claims, golden flag set, flow with a fake runner) and `launcher_smoke` (real EAWR.exe against
`launcher_fake_godot`: APPDATA and flags of instance 2, three concurrent `--instance auto`, a killed instance).

## A frozen mod manager (watchdog)

The mod manager is a Godot window that draws on the graphics card. After a graphics driver reset it can wait on the driver
for good, so its window stops answering. EAWR.exe watches it from a thread of its own (a plain Win32 window, no GPU, not
blocked by anything on the launch loop): when the manager's window has not answered a no-op message for 15 s, "Revised Launcher
is busy" comes up as a topmost window with a taskbar button that flashes. It takes the focus only when no game runs (a
running game, fullscreen or not, keeps its focus; the button flashes instead). **Force close** ends only the mod manager's
job object (the manager and its helpers, never a game) and EAWR starts the manager again. A manager that is still frozen
60 s after the prompt is ended the same way without asking. The launcher log says which one happened and the exit code:
76 for Force close, 77 for the automatic end. The whole-session Force close request of the manager's own running panel
(`force-close.json`) is unchanged and still ends everything.

Test hooks: `EAWR_WATCHDOG_PROMPT_AFTER_MS` and `EAWR_WATCHDOG_AUTO_END_AFTER_PROMPT_MS` shorten the two waits.

## Starting from the Steam library

`eawr_steam_start.exe` (`src/steam_start.cpp`) can take the place of the game's Forces of Corruption entry,
`runme2.exe` at the install root, which Steam starts for that Play choice. Revised Launcher does the swap, off by
default: it keeps the original as `runme2.eawr-original.exe` and writes `runme2.eawr.json` (`{"eawr":"<path of
EAWR.exe>"}`). The stand-in then starts `EAWR.exe --mods --game-root <that folder>`, which opens Revised Launcher,
and waits. The launcher and the game it starts are children of the process Steam started, with Steam's environment
(`SteamAppId`) and the library path inherited, so Steam's overlay, playtime and friend status apply to the game; the
"playing" status lasts as long as the launcher stays open. It starts the kept original instead only when EAWR is gone.
Steam's launch options follow `--game-root` unchanged; EAWR skips what it does not know and writes one line about it to
`launcher.log`.

Mods in the launch options (`STEAMMOD=<Workshop id>`, `MODPATH=<folder>`, first = highest priority) do not bypass the
launcher. With `--mods`, EAWR.exe takes them out of the arguments, logs them and gives them to the manager once, as
`--eawr-steam-mods "STEAMMOD=1|MODPATH=Mods\x"`. The manager selects the profile with exactly those mods in that order,
or makes a new one, and the player presses Play. A quote ends a mod's value; options that Windows left in the same
argument after it (`"MODPATH=Mods\x\" STEAMMOD=2`) are read too.

To run the original game beside EAWR while the start is set up, start the kept original from a shortcut of its own, with
its mods as arguments: `runme2.eawr-original.exe STEAMMOD=<id>`. Two EAWR games side by side take a profile each:
`EAWR.exe --instance auto --profile <id>`, or Play another instance in the launcher.

A file that carries the stand-in's mark is never started, so a stand-in kept by mistake as the original ends in a
message, not in a chain of processes. Steam's "Verify integrity of game files" puts the original back.

When Steam started it, the viewer loads the player's own `corruption\steam_api64.dll` (named by the stand-in in
`EAWR_STEAM_API`, only with `SteamAppId=32470`), initialises it and calls nothing else
(`apps/viewer/src/steam_library.cpp`). The named file is loaded only when, with links and junctions resolved, it is
that file inside the game folder the viewer was started with; anything else is refused with one log line. EAWR ships no Steamworks header or binary. The Windows player kit carries the stand-in as
`eawr_steam_start.exe` beside `EAWR.exe` (signed like the other kit programs); Revised Launcher offers the choice only
when the kit holds it, and the release checks fail a Windows player kit without it.

## Linux: `eawr` and the AppImage

`eawr` (target `eawr_launcher` on Linux) is the same launcher: `launcher_flow`, `install_discovery`, `instance` and
`launch_plan` are shared, and `src/posix_platform.cpp` replaces the `win_*.cpp` layers. It takes the same options
(`eawr --help`); `--mods` opens Revised Launcher.

- **Package layout**: `eawr`, `godot/godot.linuxbsd.editor.x86_64` (the patched Linux engine of the Linux player,
  checked against `runtime.json` as on Windows), `project/`, and with the manager `launcher/`, `eawr_mods_service` and
  `eawr_loadcheck` beside `eawr`.
- **Finding the game**: no registry. Steam is looked for under the home folder (`mods::steam::home_steam_roots`): the
  `~/.steam/steam` link, the native client's `~/.local/share/Steam`, the Flatpak client's
  (`~/.var/app/com.valvesoftware.Steam/.local/share/Steam`, and `data/Steam` of older builds) and the Snap client's
  (`~/snap/steam/common/.local/share/Steam`); each Steam's `libraryfolders.vdf` adds its other libraries, as on
  Windows. The mod core scans the same Steams for Workshop items (`steamapps/workshop/content/32470`), and the mods
  service's `game.find` uses the same search. GOG installs on Linux (Heroic, Lutris) are not searched: pick the folder.
- **Dialogs**: zenity, else kdialog (the install picker with a Browse row, the folder picker, error boxes). With
  neither installed, or with `--no-dialogs`, errors go to stderr and nothing is asked: pass `--game-root`.
- **Processes**: each child runs in a process group of its own and gets SIGTERM when `eawr` dies (the job object's
  kill-on-close on Windows). It is held at a pipe until the launcher has published it, as the Windows launcher starts
  it suspended. The manager's request folder is watched with inotify and the child's exit with a pidfd. An extra game
  instance gets `XDG_DATA_HOME` (Godot's `user://` on Linux) where Windows sets `APPDATA`.
- **Wayland**: when `WAYLAND_DISPLAY` is set (Godot then opens a Wayland window) and the player has not set
  `MESA_VK_WSI_DEBUG`, `eawr` sets `MESA_VK_WSI_DEBUG=nowlts` for its children (the game, Revised Launcher) and says so in
  `launcher.log`. It turns off Mesa's Wayland commit timing and keeps FIFO presentation (vsync). Evidence, Fedora 44 laptop
  (Intel Iris Xe, Mesa 26.2.3, GNOME 50 / mutter 50.5), 2026-12-15/18: with commit timing the game's window froze after about
  4 minutes of a LAN battle; the render thread waited forever in the Vulkan image acquire for an explicit-sync release
  that never came, while the simulation and network went on. In a private headless mutter 50.5 on the same machine, the
  same battle hung within its first minute in 6 of 6 runs (Separate and Safe render thread). The Wayland protocol trace showed
  mutter stop sending presentation feedback, buffer releases and frame callbacks after commits that carried a commit-timer
  timestamp (about one refresh after the last presented frame) and a FIFO barrier; a second window that made mutter repaint
  let the held frames through, so the compositor does not schedule its own repaint for them. With `nowlts` (Separate and Safe)
  and with MAILBOX the same runs finished, at a steady 60 fps on a 60 Hz output.
  The variable only reaches Mesa's Wayland swapchain: X11 (Xwayland) and other Vulkan drivers ignore it. Any value the player
  sets, an empty one included (`MESA_VK_WSI_DEBUG= ./<AppImage>`), is passed on unchanged. An engine started directly, not
  through `eawr`, does not get it. Checked by `launcher_linux_wayland_present`.
- **Not yet on Linux**: the frozen-window watchdog (Force close) and the desktop shortcut of Revised Launcher.

`tools/release/linux_appimage.py` packs a Linux x64 player with `eawr`, the pinned manager and the Linux mods service into
one AppImage. Its `AppRun` opens Revised Launcher; `--play` as the first argument starts the game directly. The image is
read-only: everything the launcher, the manager and the game write goes to the player's data folder.

`launcher_linux_contracts` (`tests/linux_launcher_tests.cpp`) covers the Steam folders, discovery through them, the
`/proc` process identity, the POSIX runner (held start, working folder, polling, `XDG_DATA_HOME`, a missing program)
and one whole start against a fake engine.
