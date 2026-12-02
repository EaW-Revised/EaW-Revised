# EaW Revised

[![CI](https://github.com/EaW-Revised/EaW-Revised/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/EaW-Revised/EaW-Revised/actions/workflows/ci.yml?query=branch%3Amain)
[![License: GPL-3.0-or-later](https://img.shields.io/badge/license-GPL--3.0--or--later-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg?logo=cplusplus)](docs/build.md)
[![Godot 4.7.2](https://img.shields.io/badge/Godot-4.7.2-478CBF.svg?logo=godotengine&logoColor=white)](apps/viewer/README.md)
[![Ideas board](https://img.shields.io/badge/ideas-suggest%20%26%20vote-8250DF.svg?logo=github)](https://github.com/EaW-Revised/EaW-Revised/discussions/categories/ideas)
[![Support on Ko-fi](https://img.shields.io/badge/Ko--fi-support%20the%20project-FF5E5B.svg?logo=ko-fi&logoColor=white)](https://ko-fi.com/mister_fordo)

An open-source, standalone engine reimplementation that runs **Empire at War: Forces of
Corruption** (FoC) from your own game installation.

The goal is to keep the look, feel and depth of the original game while building a
stronger foundation for larger battles, modern hardware and the modding community:

- **The complete experience:** space battles, land battles and galactic campaigns.
- **Existing mod compatibility:** load the game's data and XML/Lua mods directly, with the
  formats and behaviour mod authors rely on.
- **Modern rendering** of the original environments, ships, units and effects.
- **Better performance:** a multithreaded, deterministic simulation for demanding battles
  and ambitious mods.
- **Cross-platform:** Windows x64 and Linux x64 today (Linux ARM64 builds the core; its viewer
  is planned), with a deterministic simulation as the foundation for multiplayer.

The project is in early development: the releases are a playable preview, **not yet a
replacement** for the original game.

Have an idea or a question? Head to the
[Discussions tab](https://github.com/EaW-Revised/EaW-Revised/discussions): suggest features
and upvote others on the [Ideas board](https://github.com/EaW-Revised/EaW-Revised/discussions/categories/ideas),
or ask in [Q&A](https://github.com/EaW-Revised/EaW-Revised/discussions/categories/q-a).

> **Not affiliated.** EaW Revised is an independent, non-commercial fan project, not
> affiliated with or endorsed by the makers or publishers of the original game. This
> repository contains no game files: no models, textures, sounds, fonts, scripts or
> shader source from the original game. You need your own legitimately purchased copy of Empire at War with the
> Forces of Corruption expansion, and the project reads its data from that installation.

If you enjoy the project and want to support its development, you can do so on
[Ko-fi](https://ko-fi.com/mister_fordo). Thank you!

## Status

The latest release, v0.3.11, is an early, playable preview for Windows x64 and Linux x64; the next version,
0.3.12, is in development. Local space skirmish is playable against the AI: choose a
map, factions, teams and match options, then fight with the installed starting forces. Team games and
free-for-all games are available where the map supports them. LAN multiplayer works for up to nine
seats, and Galactic Conquest is a partly working preview. The project targets Forces of Corruption only
for now.

What works today:

- Selecting ships and squadrons, movement and attack orders, combat, station purchasing
  and upgrades, reinforcements, unit and hero abilities, tactical HUD, fog of war,
  battle audio, victory and defeat.
- Capturing space build pads, constructing mining facilities and defense satellites,
  earning mining income, and purchasing units from captured mercenary stations.
- Space-map hazards in part: asteroid fields, nebulae and ion storms are on the maps, but some of
  their effects on ships and visibility are still missing.
- A front end with single-player and multiplayer menus, profiles, settings, saved games and replays.
- LAN lobbies and lockstep multiplayer, with desync detection and in-match reconnection, and online rooms
  through an online service you enter in Network Options (an early preview).
- A galactic campaign preview: the campaign map, fleets, production, and space and land battle entry, with an
  early galactic AI that is on by default (`--eawr-galactic-ai off` switches it off).
- Reading a FoC installation: MEG archives and loose files through a virtual file system,
  the XML object registry, maps, models, textures and animations.
- A headless deterministic simulation that builds a skirmish start from game data and
  replays recorded commands with identical state hashes on every platform.
- A Lua 5.0.2 script host and a sandboxed, deterministic Lua VM for gameplay scripts.

Limits: FoC only. Galactic Conquest is partial and its AI is early; land combat is early; mod support is
unfinished; online play is an early preview; the Linux download has no launcher or mod manager yet. Combat balance, some abilities and visual effects
still need comparison with the original game, and frame-time spikes can occur in larger battles on older
graphics cards; please use the reporting steps below when they do.
The [roadmap](plan/backlog.md) and [phase plans](plan/) say what comes next.

## Play it (Windows)

You need your own FoC installation and a graphics card with Vulkan or Direct3D 12 support. The release
is code-signed only when its release notes say so; either way Windows may warn about a new download until it has seen enough
downloads of it. The player guide inside the zip explains the warning and how to check the signature and the checksum.

1. Download `eaw-revised-<version>-windows-x64-player.zip` from
   [Releases](https://github.com/EaW-Revised/EaW-Revised/releases), compare it with `SHA256SUMS.txt`, and extract the
   whole archive to a folder you can write to. No installer, administrator rights or Python is needed.
2. Double-click **`EAWR.exe`**. It finds your Steam or GOG copy of Forces of Corruption (or asks you to browse
   for the folder that contains `GameData/` and `corruption/`), reads the interface fonts out of your own game
   executable on the first start, and opens the game.
3. Pick a map and factions in the setup screen and press **Start Battle**.

## Try the space battle with your own Godot (testers and developers)

> **Which Godot?** The supported engine is our patched fork (see [which Godot to use](docs/build.md#which-godot-to-use-our-patched-engine)); the player zip bundles it. The standard Godot below is a tester shortcut: it runs the Safe render thread only, shows `UNPATCHED ENGINE`, and the tests and benchmarks refuse it.

You need your own FoC installation, Python 3.8 or newer, the standard **Godot 4.7.2**
binary, and a GPU with Vulkan support (Forward+). On Linux the game data can come from an existing Steam/Proton
installation; the viewer itself runs natively.

1. Build the viewer project from source (see `docs/build.md`); releases no longer include a separate viewer zip
   (the player zip already contains the viewer project and the patched engine).
2. Download and extract the standard Godot binary for
   [Windows x64](https://github.com/godotengine/godot/releases/download/4.7.2-stable/Godot_v4.7.2-stable_win64.exe.zip)
   or [Linux x64](https://github.com/godotengine/godot/releases/download/4.7.2-stable/Godot_v4.7.2-stable_linux.x86_64.zip).
   Put the executable beside `play-demo.cmd` / `play-demo.sh`, or supply its path when
   asked. On Linux ensure it is executable (`chmod +x Godot_v4.7.2-stable_linux.x86_64`).
3. Double-click **`play-demo.cmd`** on Windows, or run **`sh ./play-demo.sh`** on Linux.
   The launcher finds Steam libraries or asks for the install folder containing
   `GameData/` and `corruption/`. It remembers both paths under `out/`, validates and
   extracts the HUD fonts from your own expansion executable, and opens space skirmish
   setup. Choose an installed map, factions, teams and match options, then press
   **Start Battle**.
   Battles use audio, shadows and the tactical HUD. No game data or fonts
   are included in the download. Close the window to quit.

Use `play-demo.cmd --m2` or `sh ./play-demo.sh --m2` to start the fixed M2
demonstration battle directly. A finished setup battle returns to the setup screen.

For explicit paths (quotes handle spaces), either script accepts
`--game-root "<install>" --godot "<executable>"`. The environment variables
`EAWR_EAW_GAME_ROOT` and `EAWR_GODOT_EXECUTABLE` also work. An unsupported game
executable is reported before launch; `--allow-unknown-build` opts into structural
font validation for another FoC build. Launcher errors stay visible on Windows.

Controls:

- **Select:** left-click a ship or squadron icon; drag a box to select several.
  Shift adds/removes units; double-click selects matching visible units.
- **Order:** right-click space to move, or an enemy to attack. **A** arms attack
  mode, **S** stops; Ctrl+right-click gives an attack-move order. Ctrl+1..9 stores
  a group; 1..9 recalls it.
- **Buy:** select your station, open its reinforcement/production button, then
  click a unit's build icon. Available units depend on the station and credits.
- **Earn income:** move ships close to a neutral mining pad to capture it, select
  the pad, and build a mining facility from its build palette. Completed mines
  add credits over time. Captured mercenary stations offer their own units.
- **Abilities:** select a ship with an ion shot, click its ion shot button or
  press **Shift+I**, then left-click an enemy target. Right-click or Esc cancels.
- **Camera:** arrows or screen edges pan, middle-drag pans, Ctrl+middle-drag
  rotates/tilts, the wheel zooms, and a middle click resets. **Insert** opens
  the overview. **F3** toggles the performance overlay.

### Reporting lag or stutter

If the battle drops frames or hitches, a trace and a recording of that battle let us
find the cause on our machines:

1. **Quick look:** press **F3** during the battle. The overlay shows the frame rate,
   the frame time and the slowest simulation tick. A screenshot taken during a hitch
   already helps.
2. **Record a trace and the battle:** create an empty folder (for example
   `C:\EawrReport` or `~/eawr-report`), then start the launcher with two extra
   options and play until the problem has happened:

   ```
   play-demo.cmd --eawr-perf-trace "C:\EawrReport\trace.csv" --eawr-live-replay-out "C:\EawrReport\battle.eawr-replay"
   sh ./play-demo.sh --eawr-perf-trace "$HOME/eawr-report/trace.csv" --eawr-live-replay-out "$HOME/eawr-report/battle.eawr-replay"
   ```

   `trace.csv` has one row per drawn frame: the frame time, the simulation ticks and
   their cost, render CPU and GPU time, and how many units, projectiles and particles
   were active. It shows whether a hitch comes from the simulation, from preparing
   the frame, or from the GPU. The battle is deterministic, so `battle.eawr-replay`
   (written when you close the window, with `battle.eawr-replay.time.csv` beside it)
   lets us replay exactly your battle and measure it tick by tick. Both files contain
   only timings, unit counts and your in-game commands: no game data and no personal
   information.
3. **Open an issue** on [GitHub](https://github.com/EaW-Revised/EaW-Revised/issues/new/choose)
   and attach the folder's files (zip them if GitHub refuses a file type). Include
   your CPU, GPU and driver version, RAM, the resolution, the release version, and
   roughly when the problem happened (for example "two minutes in, when the fighters
   launched").

If the battle stops with an error, the viewer saves a replay up to the failing tick on
its own. It is in `%APPDATA%\Godot\app_userdata\EAWR Viewer\logs\` on Windows and in
`~/.local/share/godot/app_userdata/EAWR Viewer/logs/` on Linux, next to `godot.log`.
Please attach both.

## Quick start

### 1. Build and test the core

Prerequisites: CMake 3.25+, Python 3.8+, and one toolchain: Visual Studio 2022 (MSVC or
clang-cl) on Windows, or GCC 14 / Clang 18 with Ninja on Linux. Clang must also be on
`PATH` for the simulation boundary check ([build](docs/build.md)).

```text
git clone https://github.com/EaW-Revised/EaW-Revised.git
cd EaW-Revised
python -m pip install -r requirements-dev.txt     # optional test dependencies
cmake --workflow --preset linux-x64-gcc           # or windows-msvc, windows-clang, linux-x64-clang
```

The core builds and tests without the game. Tests that need game data report
**skipped** until you point them at your installation:

```text
# the folder that contains GameData/ and corruption/
export EAWR_EAW_GAME_ROOT="/path/to/your/game"     # PowerShell: $env:EAWR_EAW_GAME_ROOT = "..."
ctest --preset linux-x64-gcc
```

The game's fonts are not distributed either; extract them once from your own install
with `python tools/fonts/extract_eaw_fonts.py --game-root "<install>"`
([game fonts](docs/build.md#game-fonts)).

### 2. Fetch Godot and godot-cpp

The viewer is a C++ GDExtension for the pinned Godot 4.7.2 and godot-cpp 10.0.0. This
script downloads both (SHA-checked) into the ignored `out/godot/` folder:

```text
pwsh prototypes/godot/install_dependencies.ps1
```

### 3. Build and run the viewer

```text
cmake -S apps/viewer -B out/build/viewer -DEAWR_GODOT_CPP_ROOT=out/godot/deps/godot-cpp
cmake --build out/build/viewer --config Release --target eawr_viewer
```

Then open a FoC map with the pinned Godot (Windows shown; on Linux use
`out/godot/bin/linux/Godot_v4.7.2-stable_linux.x86_64`):

```text
out/godot/bin/windows/Godot_v4.7.2-stable_win64_console.exe --path apps/viewer/project -- --eawr-game-root "<install>" --eawr-map data/art/maps/_mp_land_naboo.ted --eawr-populate
```

The [viewer guide](apps/viewer/README.md) lists every mode (maps, units, effects, the live
skirmish session) and option.

## How it works

**Deterministic lockstep simulation.** Authoritative state uses checked 64-bit Q24 fixed
point with defined rounding and no floating point ([fixed point](docs/fixed-point.md)). A
[boundary check](docs/build.md#simulation-boundary) rejects floating-point types and engine
or OS includes in the simulation. Headless replay hashes are the cross-platform
determinism oracle ([replay format](docs/replay-format.md)).

**Multithreaded, identical for any worker count.** Per-entity work runs in named phases
over fixed partitions on a worker pool: workers read immutable copies and write disjoint
staging slots, and one ordered serial commit changes state. 1, 2, 4, 8 or all hardware
threads give the same hashes ([simulation](docs/simulation.md)).

**Deterministic Lua.** The authoritative [Lua sandbox](docs/lua-sandbox.md) fixes
iteration order, script time and random streams, so scripts can take part in lockstep.

**Clean-room reimplementation.** Original behaviour is established by observing the
running game and by studying the game's own debug build and published reference
material. Findings become plain-language [behaviour notes](docs/behaviour/README.md) with
rule IDs and test cases, and code is written from those notes
([clean-room rule](docs/clean-room.md)).

**Data-driven mod compatibility.** All I/O goes through a case-insensitive
[virtual file system](docs/vfs.md) that layers mods over the expansion over the base game.
Original XML tag names and Lua API names keep their meaning; unsupported features are
reported rather than guessed ([XML model](docs/xml-model.md)).

**Presentation apart from simulation.** Immutable snapshots are the only path from the
simulation to the renderer; Godot types never enter authoritative state
([architecture decisions](docs/architecture-decisions.md)).

## Repository layout

```text
apps/          Executables: viewer (Godot GDExtension), sim_headless, benchmarks, scanners
include/eawr/  Public headers of the engine-free core
src/           Core libraries: vfs, data, assets, scene, units, sim, skirmish, script,
               presentation, platform
tests/         CTest suites, fidelity scenarios, fixtures (all synthetic or our own)
tools/         Python tooling: comparers, inventories, shader translation, fonts
docs/          Contracts, decisions and behaviour notes (index: docs/README.md)
plan/          Roadmap, phase plans and data inventories
prototypes/    The retained Godot rendering prototype and the Godot fetch script
third_party/   Vendored EnTT, Lua 5.0.2 and pugixml (THIRD_PARTY_NOTICES.md)
cmake/         Shared CMake modules
```

## Ideas and feedback

Missing a feature, or have a wish for the project? Post it on the
[Ideas board](https://github.com/EaW-Revised/EaW-Revised/discussions/categories/ideas) and
upvote the ideas you want most; the most upvoted ideas are reviewed first. Search before
posting, describe the original game in your own words, and see [docs/ideas.md](docs/ideas.md)
for how ideas are triaged. Questions go to
[Q&A](https://github.com/EaW-Revised/EaW-Revised/discussions/categories/q-a), bugs to
[Issues](https://github.com/EaW-Revised/EaW-Revised/issues/new/choose).

## Contributing

Browse the [XML tag coverage report](docs/tag-coverage/report/README.md) for implemented
and remaining tags by area, or the [documentation index](docs/README.md) for other guides.

Contributions are welcome. Please read [CONTRIBUTING.md](CONTRIBUTING.md) first: it
covers the clean-room rules (never paste decompiler output, binary addresses, original
shader source or game files), the DCO sign-off, and running the tests without game data.
Security issues go through [SECURITY.md](SECURITY.md). Everyone taking part follows the
[code of conduct](CODE_OF_CONDUCT.md).

## Licence

The project's own code is released under the GNU General Public License v3.0 or later ([LICENSE](LICENSE)).
Third-party code keeps its own licence; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
