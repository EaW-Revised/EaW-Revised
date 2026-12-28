# Validation tiers

Before a PR merges, it runs the gate for its **tier**, not a compiler matrix every
time. The owner chose this on 2026-10-02. Linux x64 GCC 14 and Clang 18 run in the release batch (a
`workflow_dispatch` of `.github/workflows/ci.yml` with scope `full`) before every release. Pushes to `main` do not
start CI; the coordinator also runs batch checks on merged changes. The nightly (01:00 UTC) compiles no target (see
Nightly coverage); a red one opens an issue labelled `ci-nightly`. macOS and
arm64 run in the public repository's cloud CI (`tools/oss/public/.github/workflows/ci.yml`).
In this repository, native Linux arm64 runs only when someone dispatches the CI workflow by hand
with `arm64` set (a GitHub-hosted runner); no pull request, push or nightly runs it.

Pull request CI has no Windows compile, native or cross (owner decision 2026-12-24). Windows is covered by the per-PR
gate below: lanes cross-build every pull request head through the scheduler before merge. No MSVC build or check runs:
the nightly MSVC compile-only watch was retired on 2026-11-23 (owner) and must not be re-added.

## Which tier

`tools/ci/validation_tier.py` reads `git diff --name-only BASE...HEAD`. It prints the tier, the
area of each changed path and the exact commands to run:

```powershell
python tools/ci/validation_tier.py                          # this branch against origin/main
python tools/ci/validation_tier.py --base origin/main --json
gh pr diff 1234 --name-only | python tools/ci/validation_tier.py --stdin
```

| Tier | Changed paths | Per-PR gate | Left to the release batch |
| --- | --- | --- | --- |
| `docs` | Markdown (`*.md`) anywhere, walks included | the reader reruns: cleanroom check, doc references, tag registry check, `unit_census.py --check`, the whole Python suite (`tools/ci/python_suite.py`) and every CTest with game data | - |
| `tooling` | Python files anywhere outside the viewer areas and build steps (tools, tests, test helpers such as `tests/ui/sfnt_fixture.py`), `tools/`, `tests/ci/`, `.github/`, `config/` (except the compiler cache pin); tool data: every non-Markdown file under `docs/`, `plan/` and `analysis/` that no build step reads | cleanroom check, doc references, tag registry check, the whole Python suite and the whole Windows CTest with game data (it holds every CTest that runs Python); with tool data, also `unit_census.py --check` | Linux |
| `data` | `data/`, test fixtures, pinned replays and hashes | game-data CTest (unit census included) with one compiler, `windows-clang-ninja` on the host with the verified FoC data copy, and the whole Python suite | the other compilers |
| `sim` | gameplay and sim C++ (`src/`, `include/`, `apps/` except the viewer, C++ tests) | the configured Windows default with game-data CTest (it runs the 1/2/4/8 worker hash tests) and Linux GCC | the other Windows compiler, Clang |
| `viewer` | `apps/viewer/`, the presentation library, GPU suite tests | the viewer build and the affected GPU suites; the presentation library also builds and tests in the configured Windows root tree | the other root presets, Linux |
| `full` | the build system (every `CMakeLists.txt`, `*.cmake`, `CMakePresets*.json` and toolchain file anywhere in the tree, `cmake/`), compiler, toolchain and dependency pins (`tools/shaders/toolchain.json`, `config/compiler-cache.json`, the Godot and godot-cpp pins in `apps/viewer/dependencies.json` and `prototypes/godot/dependencies.json`, `requirements-dev.txt`, any `*toolchain*` data file), platform and foundation code (`core`, `platform`, `vfs`, `third_party`), headers with 50 or more direct includers, unknown paths | both presets per platform, the viewer, game-data CTest, the whole Python suite | - |

Only Markdown is prose. Any other file wherever it lives can feed a build:
`plan/inventories/xml-tags.json` generates the C++ schema contract of the root build and the
viewer, and the roster gate header is generated at configure time from
`data/skirmish/roster-gate.json` by `tools/inventory/roster_gate.py`. So a file that a build step
reads takes at least `sim` (`viewer` when only the viewer reads it, `full` when both builds do),
whatever its directory says. The classifier finds those files by scanning, not by a list:

- every CMake file for the tracked paths it names outside comments, `message()` text and test
  registrations (`add_test` and the project's test helpers);
- every Python script a build step runs (`execute_process`, `add_custom_command`,
  `add_custom_target`, configure dependencies), its module-level imports, and every data path
  literal in them (`"plan" / "inventories"` counts as `plan/inventories`; a directory takes all
  of its files);
- every C/C++ source for string literals naming a tracked file under `docs/`, `plan/`,
  `analysis/` or `data/`.

A test (`test_no_build_input_classifies_below_sim`) repeats that search independently and fails
when a path a build reads would classify below `sim`.

Markdown, tool data and game data have readers no path rule lists reliably: the unit census
parses the walks, and `test_live_session.py` collects a mixin from a helper module that asserts
a key of `docs/ui/perf-overlay.md` while naming no Markdown itself. A change to them therefore
runs the whole Python suite and every CTest with game data, not a computed subset. The same
holds for Python: a test imports a helper beside it (`test_extract_eaw_fonts.py`, CTest
`ui_font_extraction`, builds its fonts with `tests/ui/sfnt_fixture.py`), and a CTest runs a script
from anywhere in the tree. So any changed `*.py` file, in any tier, adds the whole Python suite
and the whole Windows CTest with game data; the classifier does not compute which tests consume
it. That CTest runs every registration, Python or not: the offload host builds the whole preset
before CTest anyway, and a regex of every Python CTest name would neither fit the remote command
line nor catch names a CMake loop builds.
`tools/ci/python_suite.py` runs one pytest per test directory (a single `pytest tests` cannot
collect the tree: files in different directories share base names). Test files written as
scripts that take CTest arguments are left out of it and run in that CTest. Together the
suite takes about ten minutes.

Mixed changes take the stricter tier. Simulation or data changes together with viewer or
presentation changes take `full`. The cheaper checks of the other areas are added to the
list: a sim PR that also edits a tool also runs the whole Python suite. Every CMake
edit takes `full`, including source-entry edits in `apps/viewer/CMakeLists.txt`,
`apps/viewer/src/**/sources.cmake`, or the shared `src/**/sources.cmake` lists.
The root libraries and viewer consume the shared
lists, so adding or removing a source requires validation of both builds.

The only computed test list left is the GPU suites of a viewer change: the changed
`tests/presentation` suite files, otherwise the suites of the changed views.

The classifier only chooses commands. The merge rules stay the same: if it says `full`, run
everything; if a command fails, the PR is not ready.

## Lighter Windows test plan (owner rule 2026-12-14, current)

This is the current per-PR, per-batch and batch-check rule. It supersedes the per-PR `--final` wording of the section below.

1. **A C++ PR:** a cross build plus only the CTest labels its diff touches (`windows_build.py` dev tier with select-targets, not `--final`),
   and replay76 only when sim code changes. Risk: a break in an untouched area is caught at the batch.
2. **One full root-CTest stage (`--final`) per batch,** on the integration head. Risk: a red needs a bisect inside the batch.
3. **The full game-data set runs only at the batch check on `main`,** never per PR and never per batch. Risk: a game-data regression is found within the day.
4. **No Windows stage for docs, macOS, CI-tooling, launcher or Python-only PRs;** they run their own tests and the light checks. Risk: a Windows-only effect of such a PR shows at the batch.
5. **Withdraw queued stages that a batch final replaces; never cancel running jobs.** Risk: none beyond a slightly later receipt.

The coordinators (MM, BF) merge on these receipts.

## Focused per-PR tests, full set on bundles (owner rule 2026-11-23; per-PR `--final` superseded 2026-12-14)

> **Superseded by the lighter plan above for the per-PR step:** a PR no longer runs `--final` with its label expression; it runs the dev tier
> with the labels its diff touches. The text below stays as the record of the label selection, `--focused` and `receipt_check.py`, which the
> batch final still uses.

A PR runs only the tests directly relevant to its changed paths; the full suite runs on merge bundles of `main`.
The choice is data, never a guess: it is the existing selector `tools/test_index/select_tests.py` (path rules in
`tests/test_labels.txt`, docs/test-selection.md), the one path-to-label map. Its label expression (always with `core`,
excluding `batch-only`) is the focused selection: the changed areas (a galactic change its `gc-*` part, see
docs/test-selection.md rule 4) plus one label for each test the diff names (a changed test file) or the PR owns.
`replay76` is set only when hash, checkpoint, net or save code changes (`REPLAY76_PATHS`, with the paths that set it
named) or a code path no rule places. There is no per-PR full set; only an empty diff or a selector failure is "full",
with the reason named.
A diff that makes `windows_build.py` add a test to the stage (a `tests/` CMake edit adds `ci_registration` and `ci_test_index`, a
`tests/ci` edit the whole `ci-tools` label, `tools/offload` or viewer CMake paths their own tests) also adds that test's least populated label
to the expression, so the label selection covers it and the job stays on the cross route. For a full-set head the command is
`python tools/offload/windows_build.py --final` with no `--ctest-labels` and no `--ctest-exclude-labels` (batch-only tests included): a label
list that names every label is routed as a full set (the fullSetHosts pin) but `receipt_check.py` refuses it for a full-set head.

```powershell
python tools/ci/validation_tier.py --focused [--base origin/main --head HEAD] [--json]
python tools/offload/windows_build.py --final --ctest-labels '<the printed expression>' --ctest-exclude-labels batch-only
python tools/offload/receipt_check.py <PR> <full head sha>    # OK (focused: <labels>)
```

The job summary records `ctest_regex`, `ctest_labels` and `ctest_exclude_labels`. `receipt_check.py` accepts a receipt
with a selection only when its labels cover `--focused` for that exact head, with no name regex and every stage passed; a selection it
cannot prove (wrong labels, labels excluded by the job or tests left out by the stage host, a second narrowing filter, a head the selector cannot read) fails closed. Receipts without
a selection (the full set) work as before. `tests/ci/test_focused_tests.py` covers the mapping and the acceptance.

Bundle full set: MM runs the full set on `main` every 6-10 merges or about every 4 hours. Red: the owning lane
bisects; the bundle's change is reverted after about 2 hours if not fixed.

## Lua binding additions: the fast tier (chief decision 2026-11-27)

A new Lua function that nothing calls yet cannot change a simulation result, so it does not need the focused tier,
replay76 and the pins. `python tools/ci/validation_tier.py --lua-binding --lua-scan <matrix.json>` decides whether a diff
is such a **pure addition** (exit 0 pure, 1 not pure, with the reasons; `tools/ci/lua_binding_tier.py`). It is
conservative: every rule is a necessary condition and anything uncertain takes the normal tier.

A diff is pure only when all of these hold:

1. **Paths.** Only binding sources (`src/script/foc/*_bindings.*`, or a binding file a host row of
   `tools/lua_api_scan/scan_config.json` names; never `src/script/authoritative/`), their tests, `plan/lua-gap-plan.json`,
   `tools/lua_api_scan/baseline.json` and Markdown. The two Lua state golden tests (below) may change their golden
   constants and nothing else. A path naming persistence, save, checkpoint, opcode, replay, snapshot, encoding,
   digest or lockstep is never pure.
2. **Only additions.** A source file only gains text: a removed or changed line fails (a line that only gained or lost a
   trailing comma or semicolon is fine). Inside an existing function or table the added text may only be
   registrations (a registrar call, a table row starting with a name literal, a bare name literal); a new top-level
   definition must be balanced. Added code that names persistence, save, checkpoint, opcode, snapshot, serialisation,
   command, commit, emit, intent, a setter or `const_cast` is a possible sim-state write: not pure.
3. **Read-only names.** Every new Lua name starts with `Get`, `Is`, `Has`, `Find`, `Can`, `Are`, `Count`, `Contains`,
   `Compute`, `Calculate` or `Lookup`. A write name cannot take the fast tier.
4. **No callers.** `python -m tools.lua_api_scan ... --out-dir <dir>` (stock and every mod profile; run it where the mods are
   installed) shows 0 call sites for each new name in its `matrix.json`, the stock profile was scanned, and no tracked Lua
   file, XML or fixture outside the diff names one. A binding referenced from stock content or a replay fixture profile is
   not pure: the scripts that call it start running it. No scan evidence means not pure.

**Fast tier commands** (printed by `--lua-binding`): `python tools/ci/main_guards.py`; one cross job
`python tools/offload/windows_build.py --route cross --final --game-data --ref <full sha> --out <dir> --ctest-regex '<regex>'`
(the one compile plus the function's own unit tests, `inventory_contracts` for `test_lua_gap_plan` and the scan tests, the two
Lua state goldens and the canary); the verdict line in the PR body. No replay76, no pins, no full focused tier. A name regex
is not a `receipt_check.py` receipt (it accepts label selections only), so the fast tier carries the by-hand receipt pair and
MM accepts it on the PR.

**Why a pure addition is safe, and the canary.** The content identity (`content_identity`, SHA-256 of the canonical unit
tables) is game data only: a binding never moves it. The script state hash is not binding-neutral by design: it hashes `save()`,
which writes the sandbox key (`identity_count`, `memory_measured`, `memory_charged`), and `memory_measured` is the logical size
of the whole registry, every host-installed global included. Each global adds a table entry, a name string and a closure. That size is
measured only after 256 KiB were charged (`Sandbox::settle_memory`), so a run that never charges that much leaves
`memory_measured` at 0 and no binding can move its hash.

A probe on 2026-11-27 (a per-process counter of walks, temporary, never merged) measured which pinned runs walk:

- No walk, so a binding addition cannot move them: all 19 replay76 fixtures (none creates a Lua sandbox), the two Lua state
  goldens (`lua_bridge_*`, `lua_persistence_*`), the galactic replay corpora and the fidelity traces. The goldens therefore
  stay as they are; only a diff that moves one needs its golden regenerated (its diff may change nothing but the golden lines).
- Walks: `skirmish_save_continue_installed` (1655 walks), `net_galactic_lobby_stock_ai` (2408), `skirmish_start_installed_contracts`
  (1744, its pin is the tick-zero state, before any walk), and the `galactic_ai_*_stock` day and diagnostic tests (tens to
  about a thousand). The in-process comparisons among them stay equal when a binding is added; they hold no literal state pin
  (`net_galactic_lobby_stock_ai`'s only literal hashes the AI data files).

The **canary** is `skirmish_save_continue_installed` plus `net_galactic_lobby_stock_ai`: the two cheapest installed runs that
cross the 256 KiB walk with the real FoC bindings. They run in the fast tier, so a binding that breaks a walking run (or its
continue-versus-uninterrupted equality) shows per PR, not at the batch-end replay76. A literal state pin added to either, or to
a new replay that creates a sandbox, reopens the question: `tests/ci/lua_binding_tier_cases.py` checks the first. Unpinned
long runs elsewhere are not part of this tier.

Follow-up, not part of this tier: making `LogicalSizer` skip host-installed objects (a baseline taken at seal) would make
additions hash-neutral by design, even for a walking run, at the cost of one pin re-record.

## Rebases keep their receipts only when nothing moved under them

A rebase keeps the compiled validation results ("receipts") of the head that was validated only
when the PR's own files are unchanged and `main` moved only in Markdown. Check it and record the
line it prints in the PR:

```powershell
python tools/ci/validation_tier.py --equivalent <validated head> [--head HEAD] [--base origin/main]
```

It compares the set of files the PR changes against `BASE` before and after the rebase, and the
mode and blob of every one of those files. It then lists what `main` changed between the old
and the new merge base. A PR's unchanged code can still break on a header, CMake option, pin,
tool, data file or test that `main` changed under it, so any path that is not a regular `*.md`
file voids every receipt: exit 1, it names what moved, and you validate again for the tier
before the merge. No later CI run stands in for that.

Markdown is not always prose either: tools and tests read it as data, some of them through
helper modules (see [Which tier](#which-tier)). When `main` moved only in Markdown, the tool
exits 0 and keeps only the compiled receipts: the compiler builds, the viewer, the GPU suites
and the replay hashes, which read no Markdown. It prints
`Source-equivalent rebase: <new> carries the N PR files of <old> byte-identically ...` and the
reader reruns for the new head, the same list a Markdown PR runs; it does not try to compute
which tests read the moved files:

- the cleanroom check, the doc references, the tag registry check, and
  `unit_census.py --check` (with `EAWR_EAW_GAME_ROOT`, on the local lane);
- the whole Python suite, `python tools/ci/python_suite.py`;
- every CTest on the host with the verified FoC data copy (`windows_build.py --preset
  windows-clang-ninja --host laptop`), which also runs the script-style tests and the C++ tests
  that read Markdown.

Record their results with the line.

## Nightly coverage

The GitHub nightly compiles no target. The native Windows compile left CI on 2026-12-24 (owner decision), and Linux
x64 GCC 14 and Clang 18 are out of the scheduled run until the release (owner rule 11-30, applied 12-03): they run
in the release batch, a `workflow_dispatch` of `ci.yml` with scope `full`, which plans both Linux x64 targets and
compares their evidence. Run that batch before every release. The nightly runs the Linux software-render viewer and
the full galactic set. Its build, comparison and `Full qualification` jobs are skipped, and `Required CI result`
checks that they were. Everything runs on the
self-hosted guests; GitHub-hosted minutes stay at zero, and ARM64 runs only when a dispatch asks
for it. The Linux build jobs run CTest without FoC game data, so the game-data CTest stays in the per-PR gate of
the `data`, `sim` and `full` tiers and of every change to Markdown, tool data or Python.

The `nightly-alert` job runs after every scheduled run on the Linux support runner. A red
nightly opens one issue labelled `ci-nightly`, or comments on the one that is already open. The
next green nightly comments and closes it. A nightly that skipped because `main` has not
changed since the last green one leaves the issue as it is.

### Full galactic set

The nightly also runs every `galactic_*` and `net_galactic_*` test except the serial release gate
`galactic_ai_campaign_release_stock`, with the installed game data, as the job `galactic-full` on the Windows
guest (CTest regex from the batch runners; the `galactic` area label is wider and does not select the same set).
It is nightly-only (a manual dispatch needs `galactic: true`) and obeys the same "main unchanged" skip. The job
is the one native Windows compile left in CI (owner decision 2026-12-24), until a cross-built replacement runs
through the scheduler. It pauses the build pool on its guest with `pool.disabled` while it runs, builds its own
clang-cl tree, reads the pool's verified game data mirror in place, and runs CTest two at
a time. The job limit is 230 minutes: up to 120 for the build, then tests that stop starting at 04:50 UTC.

It needs only the plan job, so it starts right after it. Its first step prints the
runner account and checks that it can read the game mirror and write the pool base `build host`
(an explicit path, never derived from `USERPROFILE`); without both it fails before the build with "runner account has
no access: owner/admin ACL decision". The pause file's first line is `galactic nightly run <id> started <UTC time>`;
a galactic pause older than 7 hours is stale (the job runs at most 6 hours) and the job `galactic-pause-sweep` removes
it on the next nightly, even when the gate skips the galactic job. A person's own pause is never touched.
A pool client refusing a host whose `pool.disabled` exists (legacy EAWR-5824) only works for clients at or after
`b2d9a720`; jobs from older branches still build next to the tests.

`tools/ci/galactic_summary.py` writes the run-page summary (counts, every red marked allowed or NEW, a full
per-test table) and the `galactic-<date>` artifact. A red, a skipped test or a test that never ran is allowed only
when it is listed in `tools/ci/galactic_known_reds.txt`; any other is NEW and fails the job. The job
`nightly-alert-galactic` keeps its own issue labelled `ci-nightly-galactic`: it opens or updates on a NEW red (or when
the job produced no result) and names the tests, and closes on the next run without one. Known reds alone do not
alert. The list also records the last commit verified green; update both by hand after a verified run.

## Installed replay batch group

Installed combat and motion replays run at batch/release time, separately from
synthetic replay checks. Combat/motion PRs may select this group as their own
feature test. See the [command scripts and recording workflow](../tests/skirmish/fixtures/installed/README.md).

```powershell
python tools/replay/compare_installed.py --group installed --program <sim_headless> --game-root <installation> --out <fresh-receipts>
python tools/replay/compare_installed.py --group synthetic --program <sim_headless> --game-root <installation> --baseline <synthetic-receipt.json> --out <other-fresh-receipts>
```

Fetch the executable for these comparisons with
`python tools/offload/windows_build.py --ref <head> --no-test --no-werror-probe --fetch-sim-headless out/replay-bin`.
Pass `out/replay-bin/sim_headless.exe` as `--program` and retain its adjacent
`provenance.json` with the comparison receipts. The same executable can run the
19-fixture comparison on 1/2/4/8 workers (76 runs); no private slot-copy wrapper is
needed. See worker offload.


The installed group requires all four native recordings and compares hashes,
events and snapshots against its frozen baseline on 1/2/4/8 workers. A verified
installed-data Windows job may select `^installed_replay_recording$` to regenerate
and validate only this group; it is labelled `batch-only` and is excluded from
routine PR checks.

## GC AI production exactness

For GC AI changes, compare the stock synchronized-day output against a BASE run: its final hash, delivery tallies and deterministic observation rows are the production-exactness receipt. Replay76 covers tactical/skirmish fixtures and does not exercise the GC AI. The delayed-adoption day tests compare all eleven delivery tallies against an in-process stock day: adopt1 also compares the full hash, while adoptK compares the galaxy hash because its unadopted finished window is hashed in the full state. Both keep full-hash equality across 1/2/4/8 workers. The late-inline day (`galactic_ai_synchronized_day_late`, test schedule `late`) cuts each window at its first AI tick but runs its body at its last tick but one from that cut alone; it runs the adoptK day first and requires every tick's session hash, every sweep save (two consecutive windows, every tick) and the delivery tally to equal it, and equal hashes on every tick on 1/2/4/8 workers. A save, a battle entry or any other read of the AI state finishes a waiting body first. The per-tick hash holds a finished window and its stage losses only from their adoption (both are saved, stage losses as format v2 while a window waits). The digest_mature, Republic at War and Remake variants compare the same way. These heavy rows are batch-only and are selected explicitly for final validation; the full-window adoption delay requires every P4 save to hold finished output and resumes each save on 1/2/4/8 workers.

The test-only inline `IntentOutbox` batch API has two views while a batch is open: `frontier()`, `lane_floor()`, `slices()`, `pending_intents()` and `holds_*` include that batch, whereas `pending_slices()` and `next_apply_tick()` expose adopted slices only. `encode_outbox_state` uses those adopted slices alongside the frontier and floor readers, so callers must end the batch before encoding a complete inline outbox. Its `sink()` wrapper also advances the cache generation when an intent is dropped outside a virtual tick; generation is an invalidation token, not an accepted-intent count. Production builds a separate lane-owned `OutboxBatch` and adopts its closed contents at the adoption tick.
