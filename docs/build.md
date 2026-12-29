# Build and test

The root C++20 build remains engine-independent. It does not download or link Godot,
a renderer, graphics/audio libraries, game files, shaders, or anything under
`reference/`. All configure output goes under the ignored `out/` directory.

## Prerequisites

- CMake 3.25 or newer.
- Python 3.8 or newer for test drivers.
- Clang with `clang++` on `PATH` for the compiler-backed simulation boundary test,
  even when the project itself is compiled with MSVC or GCC.
- One build toolchain matching a preset:
  - `windows-msvc`: Visual Studio 2022 x64 MSVC.
  - `windows-clang`: Visual Studio 2022 x64 with the `ClangCL` toolset. This uses
    the MSVC-compatible `clang-cl` driver, not MinGW Clang.
  - `linux-x64-gcc`: GCC 14 (`g++-14`) and Ninja.
  - `linux-x64-clang`: Clang 18 (`clang++-18`) and Ninja.
  - `linux-arm64-gcc`: GCC 14 (`g++-14`) and Ninja on a native ARM64 host.
  - macOS (no preset yet): Homebrew LLVM and Ninja; see [macOS](#macos-apple-silicon-experimental).

## MSVC 19.51 miscompile

Visual Studio 18 (MSVC 19.51, toolset 14.51.36231) compiles `n == -1 ? 0 : (1 << n)` at `/O2` as an
unconditional shift, so `n == -1` gives `INT_MIN`. Upstream Lua 5.0.2's `computesizes()` has that line, and the
first table rehash of every Lua state then reads `array[INT_MIN]`: the viewer dies with an access violation right
after the front end is ready, and the Lua tests crash (legacy EAWR-3930, EAWR-1287). The source is well defined, so this is a
compiler bug. Visual Studio 2022 (MSVC 19.44), `/O1` and `/Od` compile it correctly.

`cmake/EawrMsvcGuard.cmake` (root and viewer configure) builds and runs a small probe of that pattern with `/O2`.
A compiler that gets it right (Visual Studio 2022, a fixed Visual Studio 18) changes nothing, so the pool builds keep
their exact flags and no version number is pinned. A compiler that gets it wrong compiles the one Lua unit that has the
pattern (`src/script/sflua/upstream/ltable.cpp`, in both the root `eawr_lua_502_sf` and the viewer's
`eawr_viewer_script`) with `/Od` and everything else with `/O2`, and the configure prints one status line naming the
compiler bug. `-DEAWR_MSVC_GUARD_MODE=` chooses what happens:

- `workaround` (default): `/Od` on that unit when the probe fails.
- `refuse`: stop the configure when the probe fails or cannot be built (use it to insist on a compiler that is not
  affected).
- `off`: no probe, no workaround; a miscompiling MSVC then crashes Lua tables.

A probe that cannot be built or run on MSVC fails closed: the workaround applies, with a warning. Cross builds are
not probed. `eawr_msvc_guard_apply()` stops the configure when the unit it is told to relax is not one of the
target's sources, so a moved file cannot turn the workaround into a silent no-op.

The P0 C runtime (`third_party/lua`) already builds at `/Od`. The guard's own test is `ci_msvc_guard`.

## Configure, build, and test

Run a complete configure/build/CTest workflow from the repository root:

```text
cmake --workflow --preset windows-msvc
cmake --workflow --preset windows-clang
cmake --workflow --preset linux-x64-gcc
cmake --workflow --preset linux-x64-clang
cmake --workflow --preset linux-arm64-gcc
```

Only run a preset on its named OS and architecture. The CI workflow runs the Linux ones; it has no native
Windows compile (owner decision 2026-12-24).
The equivalent individual commands are:

```text
cmake --preset <preset>
cmake --build --preset <preset>
ctest --preset <preset>
```

The simulation-boundary checks parse sources with Clang. Configure tries a standalone
LLVM under Program Files (Windows only), then `clang++`/`clang-cl` on PATH, and keeps the
first one that compiles against the machine's C++ standard library; the Microsoft STL
rejects Clang releases older than the one it was built for. Set `EAWR_CLANGXX` to choose
one explicitly.

Optimised GCC and Clang builds compile the test executables at `-O1`; the libraries and
tools they test keep the build type's level. Configure with `-DEAWR_TEST_OPTIMIZATION=`
(empty) to build the tests at the build type's level too. MSVC builds are unchanged.
A compiler cache makes rebuilds much shorter: configure with
`-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache`, as the CI
workflow does.

## Game fonts

The UI draws with the four EmpireAtWar faces that FoC embeds in its executable
(`docs/ui/ui-layer.md`, font-provenance decision D1). They are the foundry's work, so the project
never commits or ships them. Each player extracts them once from their own install:

```powershell
python tools/fonts/extract_eaw_fonts.py --game-root "<Star Wars Empire at War install>"
```

The script reads `corruption/StarWarsG.exe` under the game root (`--exe` names the file;
without either option it uses `EAWR_EAW_GAME_ROOT`). It validates every TrueType table
directory it finds (table records, every table checksum, the whole-font checksum
adjustment, the required tables and the name table). It writes `EmpireAtWar-Bold.ttf`,
`-Light.ttf`, `-Medium.ttf` and `-Stencil.ttf` plus a `fonts.json` manifest (sizes and
SHA-256 digests) to the ignored `out/fonts/`, or to `--out <dir>`. It prints names, sizes and
digests only. Other rules:

- Inside the repository it writes only to paths git ignores, and `.gitignore` ignores font
  files everywhere.
- Only the pinned FoC builds listed in the script extract by default. Any other executable
  fails with exit code 3; `--allow-unknown-build` extracts from it anyway, provided all
  four faces are present and valid.
- `--dry-run` scans without writing.

Exit codes: 0 extracted, 2 usage or unreadable input, 3 unknown executable, 4 faces
missing, invalid or ambiguous, 5 output refused or not written.

The viewer reads the cache from `--eawr-font-cache <dir>`, else `EAWR_FONT_CACHE`, else the
checkout's `out/fonts/`. A packaged viewer has no checkout, so pass the directory the
script wrote with `--out`. Without the cache, text falls back by rule UI-F3 to the default
Unicode face and then to the engine's own font.

## Which Godot to use: our patched engine

The root C++ build never touches Godot. Anything that runs the game viewer does, and EAWR is built and tested on **our
patched Godot**, not on the official download: the fork [Thom-Ernst/godot](https://github.com/Thom-Ernst/godot), branch
`eawr/4.7.2-stable` (4.7.2-stable plus our patches: Separate-render-thread fixes, a memory fix, an AMD Vulkan driver workaround and a fix for resizing the window on Vulkan; patch list and licence notes in
[third_party/godot/README.md](../third_party/godot/README.md)). The Windows x64 exe is on the fork's releases
(`eawr-4.7.2-b6a872469`, with `SHA256-SUMS.txt`); its SHA-256 is pinned in `tools/engine_pins.json` and
`tools/release/package_release.py` (`fetch_pinned_godot.ps1` pins the SHA-512 of the release zip). The builds for the other platforms are of the older commit `5b733a90f` (the AMD workaround and the resize fix were not rebuilt for them) and are on the fork release `eawr-4.7.2-5b733a90f`, together with `SHA256SUMS.txt` and `SHA512SUMS.txt` covering every asset. They are
the editor binary (what the player folder ships on Windows), built with `production=yes` and `BUILD_NAME=eawr`.
`--version` reports `4.7.2.stable.eawr.b6a872469` on Windows and `4.7.2.stable.eawr.5b733a90f` elsewhere. To build one yourself, use the fork branch with the same options
(`python tools/offload/godot_linux_build.py` is our Linux builder); the checksums below are for comparing.

| Platform | Built | Checked | SHA-256 |
|---|---|---|---|
| Windows x64 | MSVC, `lto=full` (on the fork release) | shipped | `c8957f663a24369fa9569851542bb660c7712f73e4d20cc6382c627ac3b53a9d` |
| Linux x64 | GCC 13.3, `lto=full`, glibc 2.38 or newer | started headless, rendered a scene in software | `3faca5ebc469ee3c2bcee1da59337233660df0c2a644699f04c139da891f0c50` |
| Linux arm64 | GCC 13.3 cross-compiled, `lto=full`, glibc 2.38 or newer | built only, not run | `bca3f78546488af3b62851772f7d12a998054e8d69da0f1413aeeb479d0b87df` |
| macOS (universal) | Apple clang 17, `lto=thin`, unsigned | started on Apple Silicon (Metal), played a live space battle | `8bb66ecb051180aec755dcb4d80e9c82cf589d569fe43a2887924658b3f33208` |

The arm64 binary has never been started; treat it and the macOS binary as experimental. The macOS binary is unsigned
(ad hoc), so Gatekeeper warns when it comes from a browser download; `gh release download` sets no quarantine flag.
`lto=full` does not finish on the free hosted macOS runner, so macOS uses `lto=thin`.

## macOS (Apple Silicon, experimental)

No preset yet; the public CI job `macos-clang` runs the same commands, then also builds the viewer extension and
packages an unsigned Apple Silicon preview app (see [macos-testing.md](macos-testing.md)). Install the toolchain with
`brew install cmake ninja llvm ccache`. Apple's libc++ lacks parts of C++20 before macOS 26, so the root build uses
Homebrew's LLVM and libc++:

```sh
llvm="$(brew --prefix llvm)"
cmake -S . -B out/build/macos -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
  -DCMAKE_CXX_COMPILER="$llvm/bin/clang++" \
  -DCMAKE_CXX_FLAGS="-fexperimental-library -nostdinc++ -isystem $llvm/include/c++/v1" \
  -DCMAKE_EXE_LINKER_FLAGS="-L$llvm/lib/c++ -Wl,-rpath,$llvm/lib/c++" \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 -DEAWR_WARNINGS_AS_ERRORS=ON -DEAWR_ENABLE_SIM_BOUNDARY_CHECK=ON
cmake --build out/build/macos
ctest --test-dir out/build/macos -LE "game-data|installed-required"
```

What a player's Mac runs must not need Homebrew's libc++, so the app's programs build in a second tree with Apple's own
clang: the launcher, and for an app with Revised Launcher the mods service and its helper.

```sh
cmake -S . -B out/build/macos-app -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
  -DCMAKE_C_COMPILER=/usr/bin/clang -DCMAKE_CXX_COMPILER=/usr/bin/clang++ -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0
cmake --build out/build/macos-app --target eawr_launcher eawr_mods_service eawr_loadcheck
```

The viewer extension builds with Apple's clang too, which keeps the dylib on the system libc++ that Godot itself uses:

```sh
git clone --depth 1 --branch 10.0.0-stable https://github.com/godotengine/godot-cpp.git out/godot/deps/godot-cpp
cmake -S apps/viewer -B out/build/viewer-macos -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0
cmake --build out/build/viewer-macos
```

That writes `apps/viewer/project/bin/libeawr_viewer.macos.template_release.arm64.dylib`. Fetch the patched engine
(`gh release download eawr-4.7.2-5b733a90f --repo Thom-Ernst/godot --pattern '*macos.universal'`), check its SHA-256
against the table above, extract the fonts ([Game fonts](#game-fonts)), import the project once with
`<godot> --headless --path apps/viewer/project --import`, then start the main menu:

```sh
<godot> --path apps/viewer/project -- --eawr-game-root <FoC install> --eawr-front-end --eawr-font-cache out/fonts
```

`tools/release/package_release.py --platform macos-arm64 --build-dir out/build/macos-app --version <v> --out <folder> --godot
<godot> --launcher out/build/macos-app/apps/launcher/eawr` writes the app. `--with-mods-manager --mods-service
out/build/macos-app/apps/mods_service/eawr_mods_service` adds Revised Launcher; the app then opens it, as the AppImage does.
`--movie-decoder <folder>` (with `--launcher`) adds the [movie decoder](../third_party/ffmpeg/README.md), built on the Mac with
`python3 tools/ffmpeg_package/package.py --build <folder> --platform macos-arm64`.

### macOS player app

The player app, `EAW Revised.app`, is packed by `tools/release/macos_app.py` ([releasing](releasing.md#what-a-release-contains)).
Its launcher, mods service and load check must not come from the build above: that build links Homebrew's libc++, which
a player's Mac does not have. Build those three with Apple's clang and the system libc++, the way the viewer is built
(the packager refuses any binary that loads a library from outside the system, or needs a macOS newer than 14.0):

```sh
cmake --fresh -S . -B out/build/macos-player -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 -DEAWR_WARNINGS_AS_ERRORS=ON &&
  cmake --build out/build/macos-player --target eawr_launcher eawr_mods_service eawr_loadcheck
```

Then, with the viewer extension built and the patched engine fetched as above:

```sh
python3 tools/release/macos_app.py --godot <godot> --eawr out/build/macos-player/apps/launcher/eawr \
  --mods-service out/build/macos-player/apps/mods_service/eawr_mods_service \
  --revised-layer <layer> --version <version> --out out/release
```

`--allow-missing-revised-layer` packs a test app without the Revised layer; a layer that is given must match
`tools/release/revised-layer-manifest.json` exactly. The pinned mod manager is downloaded with `gh` unless
`--launcher-artifact` names a local copy. The mods service, load check and viewer extension must be built from the
packaged commit with no uncommitted changes (`--expect-identity <commit>`, default git HEAD), and only the viewer
project's committed files ship, so local replays and scene dumps stay behind.

The game files must be the Windows release: on a Mac, Steam only installs a game's Mac build. Download the Windows
depots of app 32470 (Empire at War Gold Pack) with a Steam depot tool, for example SteamRE's DepotDownloader with
`-app 32470 -os windows`.

What the official 4.7.2 download does, so you are not surprised ([engine guard](engine-guard.md)):

- Tests, gates, benchmarks and rig runs refuse it (the viewer exits with code 7, `EAWR-ENGINE-UNPATCHED`).
- Normal play starts, but only with the engine's own `--render-thread safe` (which `play-demo` passes to this stock engine; we have no Safe mode of our own), with
  `UNPATCHED ENGINE` in the window title and the log. It is for trying the game, not for performance numbers or bug reports.
- `prototypes/godot/install_dependencies.ps1` fetches the official engine for the prototype and the GDExtension build
  only; do not run the viewer's tests on it.

## Selected Godot prototype

The retained presentation prototype is standalone so the root headless matrix stays
engine-independent. Install the pinned Godot 4.7.2 and godot-cpp 10.0.0 inputs, then
configure and test its C++ contracts from the repository root:

```powershell
pwsh prototypes/godot/install_dependencies.ps1
cmake -S prototypes/godot -B out/godot/build/windows
cmake --build out/godot/build/windows --config Release
ctest --test-dir out/godot/build/windows -C Release --output-on-failure
python tests/presentation/godot/test_contract.py
```

Run the pinned console editor from `out/godot/bin/windows/` with `--path
prototypes/godot/project`; do not use an unrelated installed Godot.NET build. The
ARM64 package helper and exact export/run arguments are documented in
`docs/prototypes/godot.md`. Its default ARM GNU path reuses the ignored historical
cache below `out/prototypes/sdl_wgpu/deps/`; that path is cache compatibility, not a
tracked SDL source dependency. Avoid cold Godot/template rebuilds when the verified
cache is available.

## Simulation boundary

CTest runs `tools/check_sim_boundary.py` with Clang's parsed C++ AST. The checker
discovers and prints every C/C++ file below `include/eawr/sim/` and `src/sim/`; an
unrecognised file extension below those roots is an error rather than an exclusion.
It rejects floating types after desugaring, `auto` that deduces a floating type,
floating expressions/literals, render/engine/platform includes, OS I/O includes,
and direct C/POSIX/Win32 file calls. Include paths are normalized before matching,
including backslashes and `.`/`..` path segments. Text in comments is not treated
as code. Files below `include/eawr/campaign/` and `src/campaign/` get one of these rules
only, by name and without Clang: no function that follows the process locale (`std::tolower`,
`std::isspace`, `std::strtod`); `eawr/core/ascii.hpp` and `eawr/core/text.hpp` hold the ASCII ones.

To run it directly:

```text
python tools/check_sim_boundary.py --root . --clang clang++
python tests/core/test_sim_boundary.py --root . --clang clang++
python tests/acceptance/p0_01/run_boundary_supplemental.py --root . --clang clang++
```

The core and independent supplemental fixture tests expect each negative file to be
rejected for its named reason and each positive file to pass, so intentional
failures do not make the CI job red. Both run through CTest in every CI matrix job.

CI writes each CTest JUnit report to an absolute path below `out/test-results/` and
uploads that exact file. A missing report is a job failure rather than a warning.

## Warnings-as-errors proof

Project targets link the `eawr_project_warnings` interface. Imported dependencies
must be represented by imported targets/SYSTEM include paths and must not link this
interface, keeping external warnings separate without weakening project diagnostics.
CI proves `/WX` or `-Werror` on every matrix entry by injecting one deprecated call:

```text
python tools/verify_warnings_as_errors.py --root . --preset <preset> --config Release
```

The command succeeds only when the compiler build fails specifically on
`EAWR deliberate project warning probe`.

## Data race check

`EAWR_ENABLE_TSAN=ON` (off by default; GCC or clang on Linux) builds everything with ThreadSanitizer, which reports
two threads touching the same memory with nothing ordering them. Use its own build folder, and build only the tests
that need it:

```text
cmake --preset linux-x64-gcc -B out/build/tsan -DEAWR_ENABLE_TSAN=ON
cmake --build out/build/tsan --target galactic_area_ai_execution galactic_area_ai_movement galactic_area_ai_commit
ctest --test-dir out/build/tsan -R "^galactic_ai_(lane_inbox|freestore|intent_commit)_contracts$" --output-on-failure
```

These three cover the background galactic AI. A race fails its test and prints both threads' stacks.

## Include rules

Compile time is the build bottleneck, and a header costs every file that includes it.
`tools/ci/include_guard.py` (part of `tools/ci/main_guards.py`) fails on new findings in
changed files; today's findings are accepted in `tools/ci/include_guard_baseline.json`.

1. A header includes only what its own declarations need; everything else goes in the `.cpp`.
2. Forward-declare (`class X;`) when the header only uses `X*`, `X&` or `std::unique_ptr<X>` in signatures.
3. No `<filesystem>`, `<iostream>`, `<fstream>`, `<sstream>` or `<functional>` in a project header.
4. Do not add header-to-header includes of the widest headers (100+ direct includers) without a reason.
5. Include what the file uses; remove includes a change made unnecessary.
6. A "fanout" finding is only a warning. An "unused" finding is a heuristic (operators, specialisations,
   macros, ADL): when the include is needed, append `// include-guard: keep` to that `#include` line.
7. Fixing an old finding is welcome: re-run `python tools/ci/include_guard.py --update` to shrink the baseline.
8. The checker runs in seconds with no network: `python tools/ci/include_guard.py`.
