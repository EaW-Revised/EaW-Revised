# Releasing

Release assets are built on the pool from the exact public tag. The public repository's
`.github/workflows/release.yml` (source: `tools/oss/public/.github/workflows/`, like `sign-release.yml`) only verifies native Linux ARM64 and Apple Silicon after publication. Nothing is published automatically: a maintainer
reviews and publishes the **draft** release.

## Private crash symbols

Windows builds compile with embedded debug information to preserve compiler-cache
hits. `EAWR_DEBUG_SYMBOLS` defaults OFF in all configurations, including Debug:
ordinary development and pool builds link with `/DEBUG:NONE` and write no PDBs.
For local debugging, configure with `-DEAWR_DEBUG_SYMBOLS=ON` as well.
Configure both the root and viewer with `-DEAWR_DEBUG_SYMBOLS=ON` for a release
or crash-symbol package. Only the viewer, player launcher and eleven headless
tools in the release packager's `TOOLS` list then link PDBs with `/DEBUG:FULL`;
tests and other development binaries still use `/DEBUG:NONE`.
The pool's `--require-symbols` enables this flag explicitly for root and viewer
builds and requires retention/import to pass. The profiling marker enables the
same flag; the melee benchmark also configures it ON explicitly.
Release optimization stays enabled. Existing test PDBs in warm
build trees remain until explicitly removed; Ninja does not delete stale outputs.
Pool jobs retain compressed private symbol bundles for ten recent jobs, plus any
job named by an active build-slot owner. They never enter the player artifact.
The offload client verifies and imports available bundles into the coordinator's
private store (`EAWR_SYMBOL_STORE` overrides the coordinator's configured location).
CI keeps no symbols: it has had no native Windows build job since 2026-12-24.
Ordinary pool builds report retention failures as `EAWR-SYMBOLS ...
skipped: <reason>` without changing the build result. Pass `--require-symbols` to
the Windows offload client when retention and import must pass; release packaging
always requires its private symbols.

The store indexes PDBs by GUID and age and binaries by timestamp and image size.
When retained Release or RelWithDebInfo targets emit PDBs (`EAWR_DEBUG_SYMBOLS=ON`),
their CodeView records contain only the PDB basename. `/PDBALTPATH` does not change
the PDB's GUID or age, so the symbol store and `tools/symbolize.py` can still find
matching symbols. With clang-cl and lld-link, paths are prefix-mapped at compile
time only; the PDB contents have not been measured for remaining build paths.
Portable manifests under `builds/<build identity>/` record exact hashes; they carry
no build-machine paths. The coordinator store has no automatic expiry. Release
packaging requires matching Windows PDBs and writes a private symbols archive there,
outside the player downloads and public checksums. `--symbol-store` selects a
different private release store. Retain released build identities indefinitely.

To inspect a player-provided dump, run
`python tools/symbolize.py <dump> --store <private store>` with 64-bit Windows Python.
It uses the built-in Windows DbgHelp library to read the exception context and walk
dump memory, with matching private images/PDBs. Matching local system images provide
OS unwind metadata; missing metadata can truncate the stack. It never follows image
paths from the player's dump or uses a network symbol server. Optional
`--llvm-symbolizer <path>` uses the LLVM executable beside the provisioned clang-cl
for name lookup; `--debugger <cdb.exe>` selects an existing CDB installation instead.
No debugger installation is required. Dumps stay on the player's computer until
they choose to share one; neither the viewer nor the symbol tools upload them.

## Release status

The release version lives in one place, `config/release-version.json`. The root and viewer CMake projects read it (so the
project version, the mods service version and the default build identity follow it), a kit label is that version plus a
suffix `-preview.<P>.kit.<N>` (`python tools/release/release_version.py label -preview.2.kit.6`), and a release tag starts with `v` plus that version
(`python tools/release/release_version.py check-tag <tag>`; `cut_kit.py --release-tag` runs the same check). A release candidate
is tagged `v<version>-rc<N>` (`v0.3.6-rc1`, N from 1 to 999) with the release version unchanged: its label and archive names carry the
`-rc<N>`, and its update manifest is on the preview channel. A preview tag uses `v<version>-preview.<N>` with the same numbering and channel rules. A hotfix is
`vX.Y.Z.W` (W from 1 to 999) on top of a stable release branch, cherry-picks only: the release version there is `X.Y.Z.W`,
it has no `-rc` or `-preview` form, and its update manifest is on the stable channel. The launcher executables' file and product versions are generated from the same
version. The launcher pin (`config/launcher-pin.json`) is a separate
product and keeps its own version. A stable release is tagged `v<version>` (`v0.3.15`; `check-tag` accepts it while `config/release-version.json` says `0.3.15`), its label is the
bare version, and its update manifest is on the stable channel with the release notes in `notes` (`sign_release.py finish --notes-file`).
Keep a candidate local until the owner approves the public sync.

## Preview releases

A preview is an opt-in early release with fewer checks than a regular release. It may have rough edges. Saves may not carry over between previews; there is no backwards compatibility promise before 1.0.

Use a distinct version and an annotated, unsigned tag such as `v0.3.13-preview.1`. Publish the GitHub release as a **pre-release**, with Latest explicitly false. Publish signed Windows player and other Windows archives, `update-manifest.json` with the preview channel and matching tag, and final `SHA256SUMS.txt`; Linux was outside the first preview; since 12-28 every preview also carries the [Mac app](#the-mac-app). Release builds have land skirmish OFF and release cuts refuse kit overlays. For the first preview, require the checks used to merge into main (main guards and merge cross build), plus signing and signature/hash verification. Do not add a fresh-user test, Debug-archive gate, Linux 17-case gate, or extra replays/finals for this preview. The release tooling's existing evidence validation still applies; any change to those gates must be handled before the cut. The owner must authorize the release; the `sign-release.yml` release-signing environment requires the owner's approval click. Never publish before the owner's word.

The launcher defaults to Stable, rejects drafts and rejects both GitHub prereleases and prerelease-shaped tags outside Preview. Preview can select a newer valid stable or preview release; selection is followed by manifest validation and requires exactly one update manifest. Stable users therefore do not need a launcher change to avoid this preview; mark it prerelease and use a prerelease tag, with a matching preview manifest. Publishing the manifest and archive correctly is required for Preview users to install it.

**Preview players and a newer stable release (owner rule 12-07).** A player on the Preview channel is offered a newer stable release too, and keeps the Preview setting: the order is `0.3.13-preview.N` < `0.3.13` < `0.3.14-preview.1`, never a downgrade, and a later preview that is newer than the installed stable is offered again. Nothing changes in how the manifests are written: a stable release keeps `channel: stable`, a preview `channel: preview` (`update_manifest.py`, one `update-manifest.json` per release). It needs a launcher that accepts a stable manifest on Preview (a launcher release that contains eawr-launcher#184, `UpdateRules.channel_accepts`); launchers up to 0.2.4 refuse it ("The update information could not be read") until they take a release that carries the new launcher. Release checklist: (1) the launcher pin (`config/launcher-pin.json`) should name a launcher with this rule; it is not a blocker when a preview above the stable ships with it (item 2), but without it a later release where the stable is the newest build leaves Preview players on 0.2.4 or older on their build; (2) while Preview players on 0.2.4 or older exist, publish a preview whose number sorts ABOVE the stable (for example `v0.3.14-preview.1` cut from the same commit as `v0.3.13`, and publish the preview FIRST, then the stable a minute later (the reverse order briefly shows old-launcher Preview players the "could not be read" message); `v0.3.13-preview.N` sorts below it and does not help, and the generator refuses 4-part previews) so they move through a preview that carries the fixed launcher; launchers 0.2.0 and 0.2.4 were checked on both channels for this (eawr-launcher#184); (3) never copy the stable manifest's channel to `preview` to reach them, because Stable players would then refuse the stable release.

No independent game-side update check was found in the game repository; the available update check is the separate launcher. The public `sign-release.yml` workflow accepts preview-shaped tags and uses an approval environment. Signing rewrites the manifest and checksums, so distribute the signed output and its final sums.

## Cutting a release: one-hour aim, three-hour deadline

T0 is the last feature merge. Before T0, the maintainer prepares the public sync PR,
public CI, release-core qualification, notes and AI-versus-AI progression proof on the
near-final head. Record setup, seed, economy development, station technology, mixed
fleets and combat. Reserve pool/GPU capacity. Keep the public clone's push URL disabled;
only the maintainer pushes through an explicit public URL after approval. Never tag
while the owner has paused release work.

| Time from T0 | Work (parallel unless a dependency is named) | Aim / deadline |
| --- | --- | --- |
| 0–10 min | Delta re-export, all publish scans, review/update/merge the sync PR. Record private/public commit mapping; review the delta against pre-T0 qualification. | 10 / 30 min |
| 10–15 min | Maintainer explicitly pushes the annotated tag (signing optional) on reviewed public main. Pool checks out this exact public tag; tagging does not dispatch hosted work. | 15 / 35 min |
| Right after the tag push | Start the Mac app job for the tag, with EVERY release and preview cut (`gh workflow run release.yml --repo <public-repo> -f tag=<tag> -f mac_app=true`, see [The Mac app](#the-mac-app)); it was missed for v0.3.16-preview.1. Its zip goes into the release (owner 12-28); `upload_release.py` refuses a folder without it. | With the tag |
| 15–40 min | Incremental pool Release/Debug tools and online-enabled viewers, package and hash. ARM/Apple hosted verification starts only after publication, outside this critical path. | 40 / 120 min |
| As pool archives finish | Fresh-user harness on exact player and Debug bytes; prepare draft, upload tested archives, sums, notes and pool provenance. | 55 / 150 min |
| After all gates below | Owner approves; maintainer publishes manually. | T0+60 / T0+180 min |
| After the owner OKs the release | Copy `docs/console-guide.md` into the Console page of the public repository wiki (`EaW-Revised.wiki.git`) through the public export rules and the publish scan (`tools/publish_scan`). Nothing else goes to the wiki. | With publication |
| After publication | ARM/Apple verification may open a follow-up ticket; it never blocks or pulls a release. | Outside publication path |
| After publication | Close the public PRs this release contains: each outside PR ported into the development tree and now in the released public source gets one facts-only comment (shipped in v<version>, published <date>; thanks; no promises), then is closed as done (the release sync cannot show it as merged). Answer any open contributor question first. | Same day |

The **critical path** is delta export/review → exact tag → pool build/package →
fresh-user checks → approval/publication. Pool core/viewer work should use separate output trees and run concurrently when capacity permits. Escalate capacity or
delta-qualification risk at T0+30 minutes; candidate bytes must exist by T0+120 for
final checks. Cold public CI plus cold hosted builds can exceed three hours and is
not the planned fast route. No gate is removed to meet a clock.

### The Linux files run beside the Windows ones

Start the Linux build (native build, online viewer, AppImage, `update-manifest-linux.json`) at the moment the Windows cut starts, from the
commit the Windows binaries name (the kit commit `cut_kit.py` prints as `kit_sha`, which carries `tools/release/kit-label.txt`), so
publishing waits only for the signing approval. The remote build scripts pass that label to CMake themselves. Name every native binary
the packaging reads with `linux_build.py --save-file <path below the build tree>` (the eleven tools as `apps/<tool>/<tool>`,
`apps/launcher/eawr`, `apps/mods_service/eawr_mods_service` and `apps/mods_service/eawr_loadcheck`) and package from the job's `saved/<preset>` folder
(`--build-dir`, `--eawr`, `--mods-service`), with a checkout of your own: the slot's tree belongs to the next job as soon as the build
ends ([Linux builds](worker-offload.md#linux-builds-toolsoffloadlinux_buildpy)). The build host's lock can be
held for hours by a queued GitHub CI run of an outside pull request: look at `build.owner` in its lock folder and at `gh run list --status
queued` before starting, and cancel those runs (they are validated on our side). `upload_release.py` and `check_release_builds.py` read the
AppImage with `unsquashfs`, or on Linux with the AppImage's own `--appimage-extract` when the tool is missing; on Windows install squashfs-tools
or run the check on the Linux host.

### Pool assets are the primary publication route

The release owner accepts builds from our own machines. Hosted completion is **not** a
publication gate. The pool route requires all of these conditions:

- Run public CI and release-core qualification before T0. Review the final delta
  explicitly and test affected code on the final candidate; rerun broad qualification
  when the delta invalidates it. Earlier green receipts alone do not prove later
  changes. Public hosted CI is advisory for this release route; the maintainer may
  admin-merge the reviewed sync without waiting, as authorized by the release owner.
- Build pool assets from the **exact public tagged commit**, not an approximately
  equivalent private head. Record tag object, commit/tree, build commands,
  compiler/dependency identities, logs and archive SHA-256 hashes in the release
  receipt. Run publish scans and existing packaging/runtime-pin checks. Keep relay
  and networking enabled in Windows Release and Debug viewers; isolate their outputs.
- Build the Windows and the Linux files from the **same commit** with the same kit label. The lobby admits only the
  host's exact build identity (version, commit, sync format), so packages of two commits cannot play together even with
  one version number: Linux and Windows players of v0.3.12 to v0.3.14.2 could not. Put all assets and both update
  manifests in one folder and run `python tools/release/check_release_builds.py <folder>` (it needs `unsquashfs` for the
  AppImage). Exit 0 only when every archive and manifest names one build and no manifest is missing; a release is not
  published otherwise. A preview without the Linux files has only `update-manifest.json`.
- Full replay76 on the final candidate executable: 19 fixtures x 1/2/4/8 workers (76 runs), run with
  the default `--workers` (see [worker-offload.md](worker-offload.md#worker-subsets---workers)). The
  receipt must pass this gate, and a release is not cut if it exits non-zero. Pass the top-level
  `receipt.json` in the replay76 run's `--out` directory (not a group receipt inside it):

  ```text
  python tools/offload/remote_replays.py --check-full <receipt.json>
  ```

  Exit 0 only for a full, ok, `subset: false` receipt. A per-PR subset receipt (for example workers
  1+8), a failed, incomplete, inconsistent or old-format receipt exits 1; an unreadable file exits 3.
  Record the receipt path and its SHA-256 in the release receipt.
- Fresh-user harness passes **10/10 on the player and 10/10 on the Debug archive** actually
  uploaded. Use fresh folders including spaces/non-ASCII text; check hashes,
  first/repeated launch, fonts in user data, unchanged package files, setup, AI combat,
  unit purchase, mine income and the LAN/Online selector.
- Download draft assets and verify their hashes match tested bytes and SHA256SUMS.
  Review known issues and feedback links ([Ideas board](ideas.md)); all feature-specific
  release gates must pass and the owner must approve publication. Describe pool
  provenance honestly: a hosted attestation never applies to different pool bytes.
- Hosted verification starts only on the `release: published` event: no tag-triggered
  or pre-publication hosted jobs. Its native Linux ARM64 and Apple Silicon jobs are
  non-blocking. A failure comments on the one open `Post-release verification` issue
  (tag, platforms, run), and opens it only when none is open. The release-event run
  waits up to 30 minutes for the tag commit to reach `main` (a release cut from a
  release branch is recorded there after publication), so no manual dispatch is needed
  for it. **They can never block or pull a release.** The x64 assets are proven by the pool route, without duplicate hosted work.

Cut the pool package from the tagged public checkout with `python tools/release/cut_kit.py --release-tag v<version> --layer
<reviewed Revised layer> --engine-dir ... --launcher-artifact ... --changes ... --work <new dir> --host any` (or `--cross-host`), finish it with
`finish_kit.py` and add the replay76 and fresh-user receipts with `release_evidence.py`. The manifest then records the annotated tag
object (signed or unsigned), the exact commit and tree, the pinned inputs, the host receipt (tree check, input hashes, toolchain), the delivered archive
hashes and the evidence, and `kit_manifest.py verify --release` checks all of it; `tools/release/KIT-RUNBOOK.md` ("The release
package") has the rules and what each step refuses.

The maintainer creates the pool draft with
`gh release create <tag> --repo <public-repo> --draft --verify-tag`
and uploads the tested archives, update manifests and `SHA256SUMS.txt` with
`python tools/release/upload_release.py <tag> <release folder> --repo <public-repo>` (it runs `check_release_builds.py` first, refuses with exit 3 unless the Windows and Linux files are one build, then runs `gh release upload` without `--clobber`; `--dry-run` only checks); provenance files go up with a plain `gh release upload <tag> <files> --repo <public-repo>`. Download and
verify those exact bytes, then publish manually after owner approval. Hosted jobs have
no release-write permission and never create, replace, publish or delete release assets.

Pool builds retain publish scans, core CTest excluding labels `game-data|installed-required`,
separate installed-data/GPU acceptance, tagged-main ancestry,
online-enabled Windows viewers, runtime/content checks, Debug symbols and checksums.
Core and viewer compilation run concurrently when capacity permits. Restore only
verified pinned dependencies; keep Release/Debug outputs isolated. Hosted attestations
are not claimed for pool bytes: attach honest pool source/build/hash provenance.
Preliminary fresh-user checks start as soon as candidate bytes exist.

The maintainer tags and pushes the reviewed public commit explicitly (never through the
NO-PUSH remote):

```text
git -C <public-clone> tag -a v<version> <reviewed-public-commit> -m "EaW Revised v<version>"   # annotated; add -s only if a signing key exists
git -C <public-clone> push https://github.com/EaW-Revised/EaW-Revised.git refs/tags/v<version>
```

The Windows publish scan must see the reviewed LF bytes of pinned text fixtures after
checkout. Check the candidate's `.gitattributes`; never waive a fixture hash failure as
a packaging detail. Scan a clean source export rather than a warm build directory: a
retained `out/build/**/_deps/**` can contain upstream cryptographic test vectors that
look like secrets. If a maintainer configures an exclusion for those dependency caches,
keep it confined to `out/build/**/_deps/**`; never exclude project sources or archive
payloads. Independently scan the final extracted archives and SHA256SUMS before upload.

## Release notes in the update manifest

The launcher shows `update-manifest.json`'s `notes` next to an available update; when they are empty it falls back to the
release body of the GitHub listing (launcher 0.1.38 and later), and v0.3.7's manifest has `"notes": ""`. To have the manifest
carry the notes itself, write the release body (the text of the draft release, template below) to a file and pass it:

- **At packaging.** Commit the file inside the tagged tree (for example `release-notes/v<version>.md`), then add
  `"notes_file": "release-notes/v<version>.md"` to the cut's package config (the Windows pool route:
  `-NotesFile` on `Package-OnHost.ps1`; the Linux cross route: `--notes-file` on `package_cross.py`). Both end in
  `host_package.py package --notes-file`, which accepts only a file inside the source tree and hands it to
  `package_release.py --notes-file`. The manifest is delivered byte for byte, so the notes can only be set here or at signing.
- **At signing.** `python tools/release/sign_release.py finish <release dir> --signed <dir> --out <final dir> --notes-file <file>`
  rebuilds the final manifest with that text (without the flag it keeps the notes the packager wrote).

The notes are the file's text with surrounding whitespace removed (a test kit's "symbols: none" line stays in front of them).
A release without either still shows the release body through the launcher fallback.

## Release-notes template

Copy the download guide below into the draft release notes. Replace `<version>` with
its full tag (for example, `v0.3.1`); list only assets actually uploaded. Add the release's
changes, known issues and feedback links alongside it. Do not carry sizes from an older release.
Standing line while the project is before 1.0 (no save compatibility) (legacy EAWR-8648): "Saves from earlier builds are not loadable."
The game says so itself: a save from another version is refused with "made by an older (or newer) version of EAWR".

Known issue for the first release that carries launcher 0.3.4 or newer, and again in the first stable release that does: launchers up to
0.3.3 (v0.3.16-preview.1 and older) can close themselves when they offer an update while another program reads their window,
and the fix only helps once a player has it (legacy EAWR-11207). Put this in the notes: "If the launcher closes by itself right after
starting on v0.3.16-preview.1 or older, download this version by hand once and unzip it into a new, empty folder. The old launcher
could close when it offered an update while another program was reading its window. This version fixes that."

### Which file do I need?

**To play, download only the Windows player zip.** The developer zip is for modders
and developers. Every game download needs your own Forces of Corruption installation.

| File | Who needs it |
| --- | --- |
| `eaw-revised-<version>-windows-x64-player.zip` | **Everyone who wants to play on Windows.** Extract into a writable folder and double-click `EAWR.exe`. Includes the bundled Godot 4.7.2 engine, game, mod launcher (`Revised Launcher.exe`), `eawr_steam_start.exe` (the opt-in Steam stand-in Revised Launcher offers), `eawr_loadcheck.exe` to check a mod chain. |
| `eaw-revised-<version>-windows-x64-developer.zip` | **Modders and developers.** Eleven command-line simulation, asset/XML/scene/unit/sky scan, script check, HUD movie preparation and benchmark programs. See the archive's `README.md` for each program. Windows may need the Microsoft Visual C++ runtime. |
| `eaw-revised-<version>-linux-x64-player.AppImage` | **Everyone who wants to play on Linux x64.** One file: make it executable (`chmod +x`) and run it. It holds the patched Godot 4.7.2 engine and the game with the launcher and Revised Launcher (the mod manager), which find the game and Steam Workshop mods (native, Flatpak and Snap Steam) as on Windows; `--play` as the first argument starts the game without the manager. Needs glibc 2.38 or newer (Ubuntu 24.04, Debian 13, Fedora 39 or newer), OpenSSL 3, a Vulkan driver (or Mesa software rendering) and your own copy of the game. Tested with software rendering on Ubuntu 24.04; hardware reports welcome. The launcher updates the AppImage in place from `update-manifest-linux.json`. |
| `eaw-revised-<version>-linux-x64-developer.zip` | **Linux modders and developers.** The same eleven command-line tools built for Linux x64. See `README.md` inside. |
| `update-manifest.json` | **Launcher updater.** Metadata and hashes for the Windows player download; keep it beside the other release assets. |
| `SHA256SUMS.txt` | Checksums of the Windows player and developer zips. |
| `update-manifest-linux.json` | **Launcher updater (Linux).** The AppImage's name, size and SHA-256 for the launcher inside the AppImage; keep it beside the other release assets. |
| `SHA256SUMS-linux-x64.txt` | Checksums of the Linux x64 developer zip and the AppImage. |
| `eaw-revised-<version>-macos-arm64.zip` | **Mac players, at their own risk: not tested on a real Mac.** `EAWR.app` for Apple Silicon (M1 or newer) and macOS 14 or newer, with your own copy of the game (the Windows files). Not signed: allow it once with **Open Anyway** in System Settings > Privacy & Security. Online play with other Macs of this download. No in-app updater: replace the app to update. Listed in `SHA256SUMS.txt`. |

To check a Windows download, open PowerShell in its folder and run
`Get-FileHash .\eaw-revised-<version>-windows-x64-player.zip` (use your downloaded file's name).
The Hash must match that file's line in the appropriate checksum file; ignore letter case.
For Linux, run `sha256sum -c SHA256SUMS-linux-x64.txt` beside the downloaded Linux files.

A release whose players carry the movie decoder (`--movie-decoder`) also ends with this line:

> This software uses libraries from the FFmpeg project under the LGPLv2.1. Licence:
> <https://www.gnu.org/licenses/old-licenses/lgpl-2.1.html> Source: <https://ffmpeg.org/releases/ffmpeg-8.1.4.tar.xz>
> (also in the download, under `sources/`).

There is no separate Linux player zip download (owner 12-07, from v0.3.13 and v0.3.14-preview.1): the AppImage is the Linux player. `package_release.py --platform linux-x64 --godot ...` still writes `eaw-revised-<version>-linux-x64-player.zip`, because `linux_appimage.py` packs the AppImage from it and the Linux player gate runs on it, but that zip is a build intermediate: do not upload it, and `package_release.py` leaves it out of `SHA256SUMS.txt` (also with `--sums-only`).

## The Mac app

The release also offers `eaw-revised-<version>-macos-arm64.zip` (owner 12-19): no Apple Developer ID (ad hoc signature
only), not tested on a Mac, Apple Silicon and macOS 14 or newer, no updater; online play with Macs of the same build. Do not wait for
signing or a Mac. It holds only the arm64 part of the pinned universal engine: the Intel part is unsigned, and the app's
signature could not verify with it. Its text is
[readme-macos-app.md](../tools/release/readme-macos-app.md) (beside the app) and the row in the template above.

1. Once the tag is in the public repository, start the job beside the other builds:
   `gh workflow run release.yml --repo <public-repo> -f tag=<tag> -f mac_app=true`. It builds on a hosted `macos-15`
   runner from the tag: the viewer extension, the launcher, the mods service, the movie decoder, and the Revised layer
   rebuilt from the newest published release's Windows player zip against the tag's layer manifest (`-f layer_tag=<tag>`
   picks another release). A layer file that no published release holds stops the job (`MISSING`).
   The job also stops when the unpacked app's signature does not verify. A tag from before the packager signed the app needs
   its own workflow: add `--ref <tag>`.
   When no hosted Mac runner is free within about 15 minutes, GitHub ends the job with "was not acquired by Runner" before any
   step ran: start it again with `gh run rerun <run id> --repo <public-repo>`, as often as needed. The build itself took about an hour.
2. Download the zip and its `update-manifest-macos.json` into the release folder and list both in the sums. Signing does not change
   them, so they can go into the folder before the signing drop, or beside the signed files before the upload:
   `gh run download <run id> --repo <public-repo> -n macos-arm64-release -D <release folder>`, then
   `python tools/release/package_release.py --sums-only --out <release folder>`.

Signing leaves the zip's bytes alone and copies the manifest along; `upload_release.py` uploads both. The zip and its
manifest go together: Revised Launcher on a Mac offers only releases that carry `update-manifest-macos.json` (name, size and SHA-256 of
the zip), and `check_release_builds.py` refuses one without the other, or a manifest of other bytes. For a zip without one:
`python tools/release/update_manifest.py --mac-app <zip> --out <release folder> --version <tag> --build-id <public tag commit>`.
The launcher does not replace the app: it opens the release page (its `docs/design/updater.md`, "macOS").

The zip is built from the public tag, which need not be the commit of the other archives, so online and on the LAN it meets
only Macs of the same zip:
`check_release_builds.py` asks only that its own files and its manifest name one unchanged build, and `upload_release.py`
that its name carries the tag. The build takes its label from the tag, and both tools refuse an app that reports another version
than the tag (the first Mac preview had no label and showed plain 0.3.16). A folder without the Mac app is refused too; `--without-mac` is for a release the owner lets go out
without it, for example when no hosted Mac runner is free. The job has no write access to releases.

## What a release contains

For Windows x64 and Linux x64 (`tools/release/package_release.py`):

macOS support remains experimental: the [Mac app](#the-mac-app) is built apart from these archives.

A release publishes only the player and developer archives per platform. The separate viewer zip is no longer
published (the player folder already contains the viewer project; developers build the viewer themselves), and
the Debug package is not published.

| Archive | Contents |
|---|---|
| `eaw-revised-<version>-<platform>-developer.zip` | The headless tools: `sim_headless`, `sim_bench`, `path_bench`, the asset, XML, scene, sky and unit scanners, `asset_validate`, `script_smoke`, `hud_movie_prepare` |
| `eaw-revised-<version>-windows-x64-player.zip` | The portable player folder for players (below) |
| `eaw-revised-<version>-linux-x64-player.zip` | **Not published** (the input of the AppImage and of the Linux player gate). The Linux x64 player folder: the patched Linux engine (`godot/godot.linuxbsd.editor.x86_64`, pinned in `tools/engine_pins.json`), `play.sh`, the viewer project with the Linux extension, `runtime.json`, `SHA256SUMS`, licences and the player guide. Written by `package_release.py --platform linux-x64 --godot <engine> --linux-viewer <extension.so>`: the extension comes from the native Linux viewer build (the cross route builds only the Windows one), the engine and `play.sh` get mode 0755 in the zip, no launcher, symbols or mods manager are involved, and the project metadata is imported with the shipped Linux engine. `package_cross.py --linux-player` is the same step on the packaging host. |
| `eaw-revised-<version>-linux-x64-player.AppImage` | The Linux x64 player zip above with the Linux launcher `eawr`, the pinned manager (`launcher/`, from `config/launcher-pin.json` as in the Windows kit) and the Linux mods service with `eawr_loadcheck`. Written by `tools/release/linux_appimage.py --player <linux-x64 player zip> --eawr <eawr> --mods-service <eawr_mods_service> --appimagetool <appimagetool-x86_64.AppImage> --out <dir>` from the native Linux build (targets `eawr_launcher`, `eawr_mods_service`, `eawr_loadcheck`); `runtime.json` gains the launcher's and service's SHA-256. The player zip must carry the Revised layer (`Revised/Data`, which Revised Launcher lists as its built-in row); `--allow-missing-revised-layer` packs one without it for a test image only. `--sums-only` lists it with the zips. |
| `eaw-revised-<version>-macos-arm64.zip` | Not what a release publishes (see [the Mac app](#the-mac-app)). The other packager's `EAW Revised.app` for Apple Silicon (macOS 14 or newer) and its player guide. The bundle's `Contents/MacOS` holds the player layout: the native launcher `eawr`, the pinned patched macOS engine (`godot/godot.macos.editor.universal`, `tools/engine_pins.json`), the pre-imported viewer project with the macOS extension, the pinned manager (`launcher/`) and the mods service with `eawr_loadcheck`; opening the app starts Revised Launcher, `--play` starts the game. Written on a Mac by `tools/release/macos_app.py --godot <engine> --eawr <eawr> --mods-service <eawr_mods_service> --revised-layer <dir> --version <version> --out <dir>` from the Apple clang build ([build](build.md#macos-player-app)); it refuses binaries that load non-system libraries. Not signed with a Developer ID or notarised, by decision: players allow it once under Privacy & Security, as its guide (`tools/release/readme-macos-player.md`) explains. |
| `SHA256SUMS.txt` | The SHA-256 of every archive |
| `update-manifest.json` | Written beside the Windows player zip for the launcher's updater (schema 1): archive name, size and SHA-256, every file of the player folder with size, SHA-256 and component (`game`, `launcher`, `service`, `layers`), tag, version, channel (`stable`, or `preview` for a `-suffix` version; `--channel` overrides), build id (the packaged commit), `min_updater` 1 and `signature` fixed to the empty string (the manifest itself is not signed; integrity is HTTPS plus these hashes, and the executables carry Authenticode signatures once a release is signed, see Code signing). Deterministic, validated against the client's rules before it is written. Its SHA-256 is listed in `SHA256SUMS.txt`. Upload it as a release asset like the zips; the packager never uploads. |

### The player folder

Set `EAWR_REVISED_LAYER_DIR` or pass `--revised-layer <dir>` to provide the Revised layer source containing `Data/Audio` and `Data/XML`. It is copied to `Revised/Data` beside `EAWR.exe`; player and Debug packages require it; `--allow-missing-revised-layer` permits a preview without it and warns. `--public` requires the exact reviewed layer recorded in `tools/release/revised-layer-manifest.json`; missing, extra or changed files fail packaging. The advisor selection voices are included. The pool wrapper accepts `-RevisedLayer`, `-AllowMissingRevisedLayer`, and `-Public`. For a pool package produced with `-AllowMissingRevisedLayer`, run `python tools/release/add_revised_layer.py <extracted-player-folder> --revised-layer <dir> --zip <player.zip>` locally to add it and refresh the folder checksums and zip. Never commit layer content.

The layer root also carries `revised.ico`, the Revised logo the launcher shows for the built-in Revised row (it looks in `Revised/`, then `Revised/Data`, an `.ico` first). The repository owns it like the layer XML templates (`tools/revised_icon/revised.ico`, a `REPO_LAYER_FILES` row with a reviewed manifest row), and the same file is the application icon of `EAWR.exe` and `Revised Launcher.exe`: to change the logo, replace that file and its byte copy `apps/viewer/project/revised.ico` (the game window's icon when the active mod has none; `tools/revised_icon/export.py` writes both), then refresh the manifest row and both `image_allowlist` digests in `tools/publish_scan/config.json`.

`package_release.py --godot <Godot_v4.7.2-stable_win64.exe> --launcher <EAWR.exe>` also writes the player zip
(Windows x64). These existing commands keep the normal layout and never fetch a manager pin.
Opt in to the manager with `--with-mods-manager --mods-service <eawr_mods_service.exe>`; this mode requires
both pool-built executables and validates them and the pinned artifact before packaging. Use
`--launcher-artifact <manager.zip>` for a local zip matching `config/launcher-pin.json`, or omit it to
download and verify the pinned GitHub release with GitHub CLI. Manager mode adds `eawr_mods_service.exe`,
`launcher/`, `launcher-pin.json` and `Revised Launcher.exe` (which starts `EAWR.exe --mods` without a console). Build the `eawr_mods_start`
target beside `EAWR.exe`; manager packaging requires both executables from the same launcher output folder. The Windows player
also takes `eawr_steam_start.exe` (target `eawr_steam_start`, built with `eawr_mods_start`; the opt-in Steam stand-in, which must carry its mark) from that folder and
places it at the kit root; Revised Launcher offers "Start EAWR from Steam" only when it is there. `check_release_builds.py` and
`finish_kit.py` fail a Windows player kit without it.
To install the optional desktop shortcut, run `"Revised Launcher.exe" --create-shortcut`.
The native launcher is required by the player CLI; the former option to omit it has been removed.
The normal layout is `EAWR.exe` (the native launcher) (legacy EAWR-3962) at the root; `godot/` with the pinned patched
GUI runtime (the patched EAWR fork build, see `third_party/godot/README.md`: its SHA-256 must equal
`PINNED_GODOT_SHA256` in `tools/release/package_release.py` and its `--version` must
report `4.7.2.stable.eawr.b664db561` (Linux: `4.7.2.stable.eawr.5b733a90f`); the console companion is not
shipped, so no console window opens); `project/` with the viewer project and its GDExtension; `licenses/`
with the project, Godot and godot-cpp licence texts, plus `LICENSE` and `THIRD_PARTY_NOTICES.md`;
`README.md` (this repository's `docs/player-guide.md`); and `runtime.json` (Godot identity and SHA-256, launcher
and extension SHA-256); and `SHA256SUMS` (the SHA-256 of every other file in the folder). The release is
code-signed only when its notes say so (see Code signing): the player guide tells players about the SmartScreen warning and that
Smart App Control or a managed-PC policy may block it. The packager refuses to write the zip if it would carry a font, `.meg`, `StarWarsG.exe`
or other game file. `EAWR.exe` hashes that engine before starting it and compares the SHA-256 with `godot_sha256` in `runtime.json`; a
mismatch or a missing hash logs `EAWR-ENGINE-UNPATCHED` and adds `--eawr-engine-unverified` to the viewer arguments
(play is never blocked; see `apps/launcher/README.md`). The launcher starts `godot/Godot_v4.7.2-stable_win64.exe --path project -- <viewer args>`; the project selects the Separate render thread
(`rendering/driver/threads/thread_model=2`). The Safe render thread is removed (owner decision 11-28): no start file, no Options entry, no preview option. No batch file ships in the player zip.
The launcher ignores the old Safe options and never passes a render thread mode. The game still tolerates the request from an older launcher (0.1.37): it ignores it and logs one line.

Nothing is written beside the program or the game (legacy EAWR-3963). The packager runs the pinned Godot once, headless,
to generate the project's `.godot` metadata (`extension_list.cfg`, `global_script_class_cache.cfg`,
`uid_cache.bin`; the editor layout is dropped) so a read-only folder starts without importing. The project has
a single scene and no imported resources, so no `.pck` export is needed yet. At start the viewer extracts the
four EmpireAtWar fonts from the player's `corruption/StarWarsG.exe` natively (no Python) into
`<user data>/fonts`, with the same checks as `tools/fonts/extract_eaw_fonts.py`: a pinned-build list, a
structural check of every font table and checksum, and the four faces found exactly. Settings, profile, saves,
replays, LAN desync bundles, logs and the font cache are all in Godot user data; reports and captures go only
where a flag names them (the launcher passes `--eawr-report` into user data). `--eawr-font-cache` and
`EAWR_FONT_CACHE` still override the cache for tests. An unpinned build is refused with a readable message
unless the viewer is started with `--eawr-allow-unknown-build`.

The packager deletes the patched Godot's `project/bin/~*` import copies and refuses any player or Debug payload with a `~*` file or a PDB the Debug build does not own.

It also refuses a shipped binary whose build identity is not the packaged commit (`--expect-identity <commit>`, default git HEAD); builds re-run CMake configure when HEAD moves, so a warm pool tree cannot keep an old identity.

The acceptance checklist for a candidate (clean machine plus a normal user) is at the end of
[the player guide](player-guide.md).

### The debug folder

**0.3.3 ships no Debug zip (owner, 2026-11-09).** The clang Debug recipe below (`Build-DebugOnHost.ps1`) is left in place but was NOT built or verified; its PDB identities are unchecked. Verify it before the next release that includes a Debug archive.

`package_release.py --debug --build-dir <Debug root build> --platform windows-x64 --version <version> --godot <Godot exe>
--launcher <EAWR.exe>` writes `eaw-revised-<version>-windows-x64-debug.zip`. The parallel release route
uses separate worktrees (or separate hosts), each with its own `apps/viewer/project/bin`, so Release
and Debug builds cannot overwrite each other. For a single-worktree fallback, package the Release
archives first, then build and package Debug; never run both viewer builds concurrently in one worktree. It is laid out like the player folder with the viewer extension and the headless tools built in the
Debug configuration and their PDBs (`tools/`), plus `DEBUG-BUILD.md` ([the debug build guide](debug-build.md)). The
pool build uses: `cmake --preset windows-clang-ninja -B out/build/release-clang-debug
-DCMAKE_BUILD_TYPE=Debug -DCMAKE_LINKER=lld-link -DEAWR_DEBUG_SYMBOLS=ON -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded -DEAWR_DEBUG_CRT=OFF -DEAWR_WARNINGS_AS_ERRORS=OFF -DBUILD_TESTING=OFF`, the tool targets in
Debug, then `apps/viewer` with clang-cl, lld-link and `--config Debug` (see `Build-DebugOnHost.ps1`). The static C runtime keeps the programs runnable on a PC without
Visual Studio. It is the release runtime (`EAWR_DEBUG_CRT=OFF`, iterator debug level 0), so asserts and full PDBs stay on while no Microsoft Debug runtime library is linked or shipped. The Debug archive is not performance-representative. Fresh-user 10/10 on BOTH the player
and Debug archives is a publication gate.

Each archive carries `LICENSE`, `THIRD_PARTY_NOTICES.md` and `README.md`. The developer archive uses
`tools/release/readme-developer.md`; the player and Debug
archives keep the player guide, with the separate Debug guide in the Debug archive. Pool assets
carry a source/build/hash receipt; do not claim a hosted attestation for these bytes.

## Fresh-user gate and host-side packaging (maintainer tools)

The fresh-user gate runs the extracted player or Debug archive the way a new player would (restricted PATH, empty
APPDATA, a folder name with a space and a non-ASCII letter) on a GPU rig host, through the normal rig queue.
`tools/release/fresh_user/Run-FreshUser.ps1 -Package <zip> -Kind player|debug -ExpectedSha256 <sha> -Machine <host>` stages
the zip on the host, puts `fresh_user_player.py` into the worktree as the untracked suite
`tests/presentation/renderer/test_release_player_fresh_user.py` and runs it with `Invoke-RigSuite.ps1`; all collected cases must pass (currently ten)
for each archive (hashes, first and repeated launch, fonts in user data, unchanged package folder, setup, AI combat, unit
purchase, mine income, LAN/Online selector). `Run-FreshUser.ps1` builds a clean one-commit checkout of the release commit with
the suite added (the rig suite preflight refuses a dirty tree), prints a PASS 10/10 verdict from the cases, the receipt and the
host GPU evidence, and exits non-zero otherwise (`Invoke-RigSuite` itself reports "no GPU proof" for this suite because the
packaged Godot is launched by the suite, not by the runner). The suite redirects the registered renderer helpers' `subprocess.run` and
`subprocess.Popen` launches to the extracted archive's own Godot and project, and gives the Debug archive a longer
per-case budget (the Debug build is not performance-representative). The worktree must sit at the release commit. `Run-FreshUser.ps1` closes its rig sessions and removes the staged archive and its checkout on every exit.

### Linux x64 player gate

The Linux player zip (the unpublished input of the AppImage) is checked on a clean Ubuntu 24.04 box as a plain user (no sudo, an empty HOME, a read-only package
folder, software rendering). From a maintainer workstation:

```
python tools/release/fresh_user/fresh_user_linux_remote.py --package <linux-x64-player.zip> --out <local dir> \
    --game-root <FoC folder ON THE BOX>
```

The runner hashes the local zip and always hands that hash to the gate on the box; the verdict's `receipt_matches_archive` is
true only when the box's copy, a fresh hash taken after the run and the receipt file all equal it. The game folder may contain
spaces (for example `Star Wars Empire at War`).

The box is reached through environment variables only (nothing host-specific is committed): `EAWR_LINUX_FRESH_HOST`,
`EAWR_LINUX_FRESH_USER` (plain user), `EAWR_LINUX_FRESH_IDENTITY` (ssh key), optional `EAWR_LINUX_FRESH_KNOWN_HOSTS`, and
`EAWR_LINUX_FRESH_GAME` (default for `--game-root`). `--game-root` is required: without the game folder the run exits 2 with a
message, because a gate that skips the game cases must never pass.

The box needs `xvfb` (a virtual display) and `mesa-vulkan-drivers` (the lavapipe software Vulkan driver) as the gate's own
tooling. They are not player dependencies; a player brings a real display and GPU driver. If either is missing the
`gate_tooling` case fails and names it. Nothing else may be installed: a library the player needs but does not ship shows up
as a failed case.

`PASS 17/17` means every one of these passed: `zip_modes` (exec bits inside the archive), `sums`, `exec_bits`,
`runtime_engine_hash`, `ldd_complete`, `glibc_floor`, `engine_version`, `gate_tooling`, `play_check` (`play.sh --check` prints
"checks passed"), `foc_missing` (exit 3 and the "cannot find your Empire at War" message, with an empty folder and with no
argument in an empty HOME), `start_reaches_screen` (`play.sh` reaches the main menu), `clean_quit` (the Escape helper reported a window and exit 0, the game exits 0 by itself, and under load the helper waits for the front-end-ready line and re-sends Escape every 15 s for up to 720 s; and
`last-run.json` says `clean_quit`; a kill by the timeout or another exit reason is a failure), `online_lib_runtime` (the Online route reports its lobby source as exactly `online` at runtime in the engine log; a `lan`
fallback fails; not just a clean `ldd`), `logs_written` (`last-run.json` and the engine log appear in the empty HOME), `skirmish_runs` (900 ticks against the AI
under software rendering, sim hashes equal), `user_dir_only` (HOME gets only the game's state, engine data and caches and
`/tmp` gains nothing) and `package_unchanged`. It says nothing about hardware GPU rendering or other distributions.

The verdict (`fresh-user-verdict.json`, platform `linux-x64`) goes into the release manifest with
`release_evidence.py ... --fresh-user-player <windows verdict> --fresh-user-linux <this verdict>`, next to the Windows player
and Debug verdicts, whenever the release ships a Linux player.

`tools/release/pool_host/Package-OnHost.ps1` packages a finished pool build on the build host that holds it (a staged copy of
the slot tree, so later jobs cannot disturb it) with `package_release.py --with-mods-manager`, the pinned patched Godot and
the pinned manager artifact, with `--expect-identity <the commit being packaged>` (the packager removes the engine's `~`-prefixed import copies itself and refuses any shipped
binary that embeds another commit's build identity, so a warm pool tree cannot ship stale bytes; the staged copy has no `.git`, hence the explicit
commit; `-ViewerTree` takes the viewer extension and its PDB from the slot that built the viewer, because a viewer zip carries no PDB); `Build-DebugOnHost.ps1` builds the Debug tools and the online-enabled Debug viewer on a
different host in its own tree, holding one of the host's build slot locks. Both take every path as a parameter.

## Owner test kits (not releases)

An owner test kit is built like a release but is local and unsigned, and published only to invited testers through the [private channel](#private-test-kits). Two rules (owner, 2026-11-03/04):

- **Engine:** the kit takes its engine only through `tools/release/kit_engine.py` (`stage_engine`: the pinned patched player and console exe from `tools/engine_pins.json`, fail closed on anything else). Run `python tools/release/kit_engine.py verify <kit folder or zip>` before handing the kit over. Never copy `godot/*` from an older kit.
- **Layout:** the kit is the player layout, the same file list as a release player folder: `EAWR.exe`, `Revised Launcher.exe`, `eawr_steam_start.exe`, `eawr_loadcheck.exe`, `eawr_mods_service.exe`, `godot/`, `launcher/`, `launcher-pin.json`, `project/`, `Revised/`, `runtime.json`, `SHA256SUMS`, `README.md` (plus `LICENSE`, `THIRD_PARTY_NOTICES.md`, `licenses/`). It is built by `tools/release/package_release.py --with-mods-manager` through `tools/release/pool_host/Package-OnHost.ps1`, from a root-tools build of the same commit (EAWR, Revised Launcher, the Steam stand-in, the mods service, the load check and the tools). The old dev layout (`start_test.py`, `demo.py`, `start-*.cmd`) is not an owner kit. Compare the finished folder's file list with the last accepted kit before reporting it ready.

The cut also writes a hash-pinned `kit-manifest.json` (plan, host and finish sections) that `finish_kit.py` checks and delivers as
a sidecar `<kit>.zip.manifest.json`; see the [owner kit runbook](../tools/release/KIT-RUNBOOK.md#the-kit-manifest). The manifest is
hash-pinned and checked against git objects, not signed: signing is out of scope, and its `host` section is host-attested.

### Owner test kit (one job)

The tracked [owner kit runbook](../tools/release/KIT-RUNBOOK.md) covers the cut and finish commands.
One pool job builds and packages a kit; no hand re-run of `package_release.py`:

```
python tools/offload/windows_build.py --ref <sha> --viewer --viewer-relay-only --preset windows-clang-ninja-relay --require-symbols --no-test --no-probe-build --no-werror-probe --host <host> --package-on-host cfg.json --windows-pool-ok "release packaging" \
  --target sim_headless --target sim_bench --target path_bench --target asset_scan --target asset_validate --target xml_scan --target scene_scan --target sky_scan --target unit_scan --target script_smoke --target hud_movie_prepare --target eawr_launcher --target eawr_mods_start --target eawr_mods_service --target eawr_loadcheck
```

`eawr_mods_service` and `eawr_loadcheck` are not in the default `ALL` target, so the explicit target list is part of the recipe (`--target` is accepted beside `--viewer` when a root preset is given). `--viewer-relay-only` skips the plain viewer build (the player ships only the relay viewer, which overwrites the plain one in `apps/viewer/project/bin` anyway; about an hour saved on a cold tree). The whole remote command must stay under 8000 characters (`tests/ci/test_windows_build.py` measures 7761 on build host).

`cfg.json` names `version` (`<semver>[-<label>]`, label `[0-9A-Za-z.+-]`, e.g. `0.3.2m-f8bf25ed` or `0.1.0+4e2da633`), `godot` (the patched engine), `launcher_artifact` (the pinned manager zip), and optional `viewer_tree`. Host paths may be relative to the granted host's base; absolute paths are also accepted for explicitly selected hosts.

Linux and Windows pool hosts require PowerShell 7.6.0 or newer; verify `pwsh --version` during host setup. The Windows provisioning script rejects an older machine-wide installation.

For a pool-selected host, replace `godot` and `launcher_artifact` with
`"local_inputs": {"engine_dir": "<local engine directory>", "launcher_artifact": "<local launcher zip>"}` and add
`"plan": "<plan.json of the cut>"` (`cut_kit.py` writes it; the plan names the kit commit, which must be `--ref`, and carries
`tools/release/host_package.py` as a payload file). The directory must contain both pinned Windows engine executables. The
client checks the inputs exist before queueing, then copies them and the plan to a job-specific directory under the selected
host's base only after the job acquires its slot. The host runs `tools/release/host_package.py verify` from its own tree
(after comparing that file's blob id with the plan's): it verifies the tree is the kit commit with no changed tracked file, the
transferred hashes and the pins in the plan, stages the engine through `kit_engine.py`, and the packager verifies the
launcher against the cut's pin. Missing or mismatched inputs fail the job; a failed transfer is reported by the client within
seconds.
For a public package, add `local_inputs.revised_layer` pointing to a zip whose root contains the reviewed layer's
`Data/Audio` and `Data/XML` directories, and set `public` to `true`. The selected host verifies the transfer and safely
extracts it; the packager checks the extracted files against the reviewed manifest. A pre-staged `revised_layer`
path relative to the host base is also supported.
For the [movie decoder](../third_party/ffmpeg/README.md), add `local_inputs.movie_decoder` pointing to a zip of the Windows
package folder (`cut_kit.py --movie-decoder <folder>` makes it). The host checks its hash and unpacks it; the packager verifies
the content against `third_party/ffmpeg/lock.json`. A public package without it is made with a warning.
The [shader translator package](shader-runtime-package.md) goes the same way as `local_inputs.shader_runtime`; `cut_kit.py`
finds it by itself, for a release too, and refuses a cut without it unless `--no-shader-runtime` is given.

For a Linux cross-build, `linux_cross_build.py --ref <sha> --host <cross-host> --kit --no-test` builds the kit targets,
relay viewer and private symbols under the normal VM admission and slot queue. On the source checkout that owns those
outputs, `tools/release/package_cross.py --sha <sha> --version <version> --build-dir <root-build> --engine-dir <engine-dir>
--launcher-artifact <zip> --symbol-store <private-dir> --out <output-dir> --allow-missing-revised-layer` runs the same
player packager and symbol checks, plus `--linux-import-godot <exe>`: the pinned official Linux Godot 4.7.2 editor
(`python tools/release/godot_linux_import.py fetch <dir>` downloads it and checks the release's SHA-512 and the exe's SHA-256).
The editor writes the project's `.godot` metadata (`godot --headless --path <project> --import`; the viewer project has no
imported resources, so that is three small files, byte-identical to what the patched Windows exe writes). The shipped Windows
exe is copied as a file and identified by its pinned SHA-256 and the fork commit embedded in it; it is never run on Linux and
no Wine is involved. The resulting host receipt records the Linux editor's version and SHA-256 under `toolchain.linux_godot`.
The resulting archive still needs the normal Windows fresh-user and GPU verification before delivery.

For a queued build and package on the cross host, pass `--kit --no-test --package-on-host <config.json>` to
`linux_cross_build.py`. Use the same `local_inputs` object as the Windows pool configuration and add `linux_godot`, the
Linux Godot editor's path relative to the host base (for example `tools/godot-4.7.2/Godot_v4.7.2-stable_linux.x86_64`), and
`plan`, the `plan.json` of a kit cut (`cut_kit.py` writes it). The slot holder runs
`tools/release/host_package.py verify` from its own tree after comparing that file's blob id with the plan's, which checks the
tree, the plan and the staged input hashes (see `tools/release/KIT-RUNBOOK.md`), and produces a hash-verified
`package.tar.gz` containing the release artifacts and private symbol store. `cut_kit.py --cross-host <host> --linux-godot
<base-relative-path>` automates this route and prepares the work directory for `finish_kit.py`.
The job checks that Linux Godot editor (`godot_linux_import.py verify`) and a configured host Revised layer folder before it
builds, and stops at once with `EAWR-STATUS this host cannot package a kit: ...` when one is missing or is another version.

The fresh-user gate exercises Windows process launch, user profiles and the installed graphics driver, so it runs on a
Windows GPU host after packaging. Player crash-dump symbolization uses Windows DbgHelp and likewise stays on Windows;
PE/PDB identity checks and symbol-store creation themselves are portable. The existing `Build-DebugOnHost.ps1` route
uses the Windows build environment and `Package-OnHost.ps1` uses `robocopy`; the cross route does not invoke either. Both
routes check their inputs with the same `host_package.py`.

A cross-built Debug archive links the static release runtime (`EAWR_DEBUG_CRT=OFF`), so the host needs no Debug CRT
or UCRT libraries (no `release-debug-crt` directory). Pass
`--kit-debug --no-test --package-on-host <config.json>`; set `debug` to `true` in that config and add
`local_inputs.release_dir` containing `EAWR.exe`, `Revised Launcher.exe`, `eawr_mods_service.exe` and
`eawr_loadcheck.exe` from the same commit's Release build. The packager checks the embedded identities and retains
the Debug symbols. Verify the Debug archive with the Windows fresh-user gate before a release that includes it.

When the job cannot link with symbols (no `--require-symbols`, or a viewer reused from a job without them), add `"symbols": false` to `cfg.json` (`-NoSymbols` on Package-OnHost, `--no-symbols` on `package_release.py`). The kit then keeps no private symbol archive and its `README.md` and `update-manifest.json` notes say `symbols: none (test kit)`. `"allow_missing_revised_layer": true` (`-AllowMissingRevisedLayer`) packages without the private Revised layer, which is not on the pool hosts; the owner-kit finish step adds it locally. `--public` refuses `--no-symbols`. Without it the packager checks every retained binary for a PDB identity first and lists all that lack one ("rebuild with `--require-symbols` (and `--viewer`)"). `Package-OnHost.ps1 -BuildDir` defaults to `out\build\windows-clang-ninja-relay` and fails at once when that directory or an expected binary is missing.

## Private test kits

A finished owner kit can be handed to invited testers through the launcher's opt-in **Private** channel. Kits are releases of
the private game repository, never of the public one, and one command publishes them:

```
python tools/release/publish_kit.py --kit <kit>.zip [--notes changelog.md] [--dry-run] [--repo owner/name]
```

- **Input.** The delivered `<kit>.zip` (or the kit folder beside it) with the `<kit>.zip.sha256` and `<kit>.zip.manifest.json`
  files `finish_kit.py` writes. A zip whose SHA-256 differs from either, a sidecar that does not describe the zip, or a
  release-mode sidecar is refused before anything is read from GitHub. `--notes` is the changelog: it becomes the release body
  and the manifest's `notes`, which the launcher shows to the tester.
- **Repository.** `--repo`, else the `EAWR_KIT_REPO` environment variable, else this checkout's `origin`. The command asks
  `gh` whether the repository is private and refuses a public one. Nothing in the source names a repository.
- **Version and tag.** The version is the label compiled into the kit, `<version>-preview.<P>.kit.<N>` (for example
  `0.3.16-preview.2.kit.6`): `P` is the last published preview of that version, 0 when there is none yet, and `N` the kit number.
  The launcher's header, its update check and the tag `kit-<label>` therefore name the same thing, and the order is
  0.3.16-preview.2 < 0.3.16-preview.2.kit.6 < 0.3.16-preview.3 < 0.3.16. The operator picks the label at the cut
  (`cut_kit.py --label`); the command does not number kits itself.
- **Suffix gate.** A kit or preview whose programs report the plain version is refused at every step: `cut_kit.py` (a label the
  game does not report, or a base commit whose `game_release()` does not know kit labels), `finish_kit.py` (the label in every
  program), `publish_kit.py` (the same, read from the zip, and a kit that does not rank above the published ones),
  `check_release_builds.py` and `upload_release.py` (every archive of every platform and every update manifest against the tag).
- **Repository listing.** The launcher lists only non-draft `kit-*` tags, so a kit never shows up in Stable or Preview, and a public
  tag in the same repository is never offered as a kit. An existing tag is refused, never reused.
- **Manifest.** `update-manifest.json` is built by the generator the public release uses (`update_manifest.py`) with channel
  `private`, tag `kit-<version>`, the kit commit as the build id, and every file's SHA-256, then validated with the launcher's
  own rules. `SHA256SUMS` lists the zip and the manifest.
- **Release.** `gh release create` with the zip, `update-manifest.json` and `SHA256SUMS`; target = the kit commit (the kit's base
  commit when the repository only has that, which the command says); `--latest=false`; not a draft and not a pre-release (a
  pre-release would make it look like a public one and a draft is invisible to testers). It prints the release URL and then
  re-reads the release to confirm it is published, not pre-release, not the latest and holds all three assets (exit 5 if not).
- **Dry run.** `--dry-run` runs every read-only check, writes the manifest, sums and notes into `--work` (a temporary folder is
  kept and named when it is not given) and prints the exact `gh release create` line. It creates no release and no tag.
- **Access.** Each tester gets a fine-grained read-only token (Contents: read, that repository only, expiry within a year,
  revocable per tester), created and handed out by the owner privately; tokens never go into chat, tickets or files.

Exit codes: 0 done, 2 usage, 3 a check refused, 4 a `gh` call failed, 5 created but the final check disagrees.

## What a release does not contain

- **No game data.** Players need their own installation of Empire at War with the Forces of
  Corruption expansion; the tools and the viewer read it with `--eawr-game-root` (or
  `EAWR_EAW_GAME_ROOT`). No models, textures, sounds, fonts, scripts or shader source from the
  original game are ever included.
- **No Godot in the developer zip.** The player and debug zips bundle the pinned runtime
  (`tools/release/fetch_pinned_godot.ps1` downloads and checks it). To run the viewer without the player zip (built from source: the viewer is no longer a release asset), download the
  pinned patched Godot 4.7.2 binary (or the stock official 4.7.2 for the viewer alone) and install Python
  3.8 or newer, then run `play-demo.cmd` (Windows) or `sh ./play-demo.sh` (Linux)
  from the viewer project folder. The launcher discovers or asks for the game
  and Godot paths and extracts validated fonts into its local `out/fonts/` before
  opening space skirmish setup. (The player folder does this in user data instead.) Choose a map, factions and teams to start a
  battle with the lit interactive camera, audio and HUD enabled; `--m2` keeps
  the fixed demonstration battle available. See the
  [README](../README.md) and [the viewer guide](../apps/viewer/README.md).
  A standalone exported viewer is a later step (`apps/viewer/tools/export_package.py` already bundles
  the Godot licence texts for it).
- **No graphical test results.** GPU tests are not run on the hosted runners.

## Windows installer

A per-user setup program offered beside the portable player zip, which stays. **It is not published without the owner's
word**: the signing workflow builds it only when `installer` is ticked, and `upload_release.py` uploads it only when the
release folder holds it, and then only a setup that is named for the tag, listed in `SHA256SUMS.txt` with its SHA-256 and
signed; any other `*-setup.exe` in the folder (a local unsigned build, a leftover) refuses the upload (exit 3).

```sh
# unsigned, for testing, from any Windows player zip (needs NSIS 3.08 or newer: `makensis`, Windows or Linux)
python tools/release/build_installer.py eaw-revised-<tag>-windows-x64-player.zip --out <dir> [--makensis <exe>]

# signed, on the signing host, after `finish` (the workflow's Installer step)
python tools/release/sign_release.py installer <unsigned release dir> --final <final dir>
```

The second command builds the setup from the **final, signed** player zip, so the programs inside it are the signed ones,
signs the uninstaller while NSIS builds it and then the setup file, adds the setup to the final `SHA256SUMS.txt` and notes
it in `signing-receipt.json`; `verify` checks it like the other signed files. The signing host needs the `nsis` package
(`tools/release/signing_host/setup-signing-host.sh` installs and checks it; a host set up earlier needs
`apt-get install nsis` once).

| | |
|---|---|
| File | `eaw-revised-<tag>-windows-x64-setup.exe` |
| Tool | NSIS (zlib/libpng licence), zlib compression only, script `tools/release/installer/eawr-setup.nsi` |
| Version | the release version, as `Revised Launcher.exe` carries it |
| Folder | `%LOCALAPPDATA%\Programs\EaW Revised`, no administrator rights (`/D=<folder>` for another empty folder; the path may be at most 259 - 40 - the longest file path of the zip characters, 146 for v0.3.15, so that `updates\versions\<version>\` still fits Windows' 260) |
| Contents | exactly the files of the player zip, plus `uninstall.exe` |
| Shortcuts | Start menu `EaW Revised`; desktop `EaW Revised` only when ticked (`/DESKTOP` with `/S`) |
| Entry | Apps and features / Add or remove programs, per user |

- **Updates.** The install folder is an ordinary player folder: the launcher downloads newer versions into `updates\`
  inside it, as in an unzipped copy. The version shown in Apps and features stays the one the setup installed.
- **Running setup again** (newer or older) removes the files the previous setup wrote and writes its own; `updates\` and
  the shortcuts stay, and the launcher still starts the newest version it has.
- **Uninstall** removes the files setup wrote, `updates\`, the shared engine copy (`%LOCALAPPDATA%\EaW Revised\engine`) and the shortcuts. Settings, saved games, replays, profiles
  (`%APPDATA%\Godot\app_userdata\EAWR Viewer` and `EAWR Mods`) and mods in the game folder stay. A box that is not
  ticked by default removes those two user data folders too (`/REMOVEDATA` with `/S`); mods are never removed. A file
  someone else put into the install folder stays, and then so does the folder.
- **Whose folder it is.** Setup writes `eawr-setup.marker` next to `uninstall.exe` and an `InstallLocation` value in its
  HKCU Apps and features entry. It runs a folder's `uninstall.exe` (to replace the previous files) only when the marker
  and an entry naming that very folder are both there; any other folder that holds files, such as another program's with
  its own `uninstall.exe`, is refused with exit code 3 and left alone. The entry names one folder, and an account has one
  entry: while an installation is registered and its folder still holds `uninstall.exe` and the marker, setup into any
  other folder (`/D=`) is refused with exit code 3 and a message naming the registered folder. Remove the first
  installation, or install over it by choosing its folder.
- **A portable copy** on the same PC is not touched: setup refuses to write into a folder that holds other files. The two
  have their own folders, their own `updates\` and update channel, and their own shortcuts, and share the per-user data:
  settings, saved games, profiles. Removing that data at uninstall therefore also removes it for the portable copy.
- While the game or the launcher runs from the install folder, setup and uninstall ask to close it (silent: exit code 2).

## Code signing

Windows executables are signed with Azure Artifact Signing (Authenticode, SHA-256, RFC 3161 timestamp). A release is
**signed only when its notes say so**: the first signed release is the one whose signed bytes passed the clean Windows PC check
below. Until then releases are described as unsigned, and the player guide keeps the unsigned wording. Git tags are a separate
matter: they stay annotated and unsigned.

### Runbook: signing a release

Runs after the unsigned release is built and its draft exists, before anything is published.

1. Drop the unsigned release archives and `SHA256SUMS.txt` (plus `update-manifest.json`) on the signing host as
   `inbox/<tag>/`, and compute `sha256sum SHA256SUMS.txt` locally.
2. Start `sign-release.yml` in release mode with the tag and that SHA-256
   (`gh workflow run sign-release.yml -f mode=release -f tag=<tag> -f sums_sha256=<hash>`). The owner approves the
   `release-signing` environment.
3. The job signs the listed binaries inside the archives, re-zips, and rewrites the hashes and `SHA256SUMS.txt`.
4. The job verifies every target and **fails the release** if any binary is unsigned or does not verify (signature,
   timestamp and the expected signer). Nothing is published from a failed run.
5. Fetch `outbox/<tag>/` and publish the signed archives and the new `SHA256SUMS.txt` to the draft. The unsigned set
   stays with the release evidence.
6. Last check: extract the signed player archive and run `pwsh tools/release/verify_signatures.ps1 -Folder <folder> -ExpectedSubject <name>`.

The details of each step follow.

### Flow

1. The pool builds and packages the release **unsigned**, exactly as above. Keys and credentials never exist on a build worker.
2. A maintainer drops the finished release directory (archives, `SHA256SUMS.txt`, `update-manifest.json`) on the dedicated
   signing host and starts the `Sign release` workflow (`tools/oss/public/.github/workflows/sign-release.yml`), which runs
   only on that host's self-hosted runner and only after the repository owner approves it in GitHub. The host holds no
   secret: the Azure login is a federated OIDC credential bound to the workflow's environment. Setup:
   [tools/release/signing_host/README.md](../tools/release/signing_host/README.md).
3. `tools/release/sign_release.py` does the work in four steps. `plan` checks the dropped files against `SHA256SUMS.txt`, the SHA-256
   named in the request and the update manifest's tag, and classifies every Windows executable against
   `config/signing-targets.json`: a binary with no decision fails the run, so a new executable needs a line there.
   `sign` signs the listed files with the pinned `jsign` (`config/signing-tools.json`), refuses a result that changed more
   than the signature, and writes `signing-receipt.json`. `finish` (no credentials) puts the signed files back, rewrites
   `runtime.json`, the folder `SHA256SUMS`, `update-manifest.json` (its `signature` stays `""`) and `SHA256SUMS.txt`.
   `verify` proves the final set. Without the `SIGNING_*` account variables `sign` is a dry run that signs nothing.
   `finish --notes-file <release body>` puts the release notes into the final `update-manifest.json` (see "Release notes in the update manifest").
   `installer`, only when asked for, builds and signs the Windows installer from that final set (see "Windows installer").
4. The maintainer fetches the result and runs `python tools/release/sign_release.py verify <release dir> --final <final dir> --subject <name>`
   (and the fresh-user gate on the signed bytes), uploads the final archives to the draft, and the rest of the recipe applies unchanged.

What gets signed: `EAWR.exe`, `Revised Launcher.exe`, `eawr_steam_start.exe`, `eawr_mods_service.exe`, `eawr_loadcheck.exe`, the viewer DLL
and the headless tools, in the player, Debug, tools and viewer archives. **Not** the patched Godot exe: its SHA-256 is the
engine pin (`tools/engine_pins.json`, `kit_engine.py verify`, `godot_sha256` in `runtime.json`), and signing it needs a pin
change of its own. Run the clean-PC check below with Smart App Control on; if the unsigned engine is blocked there, that pin
change comes first. Also **not** the FFmpeg libraries and the two libraries of the shader translator package: they are unmodified
third-party builds, and the viewer loads the translator's only with their pinned SHA-256. Other third-party files keep their own signatures.

### How to verify a signed release

- On Linux or Windows with Python: `python tools/release/sign_release.py verify <unsigned release dir> --final <downloaded or final dir>`
  needs the unsigned set and checks that every signed file has the same code bytes as its unsigned original, every listed file
  is signed, and the hashes and manifest agree. With `osslsigncode` installed it also verifies each signature against the
  Microsoft root pinned in the repository, which it passes as the timestamp CA as well (`-CAfile` and `-TSA-CAfile`). `--subject <name>` (or `SIGNING_SUBJECT`) is required and is checked against each
  signature: the Microsoft root also trusts other Artifact Signing customers, so a valid chain alone does not say it is ours.
- On Windows, for the extracted folder a player would get: `pwsh tools/release/verify_signatures.ps1 -Folder <folder> -ExpectedSubject <name>`
  (status `Valid`, timestamp present, trusted chain for every listed file; it also fails when a file that
  `required_in_player` in `config/signing-targets.json` names is missing from the folder), or by hand
  `Get-AuthenticodeSignature .\EAWR.exe | Format-List` and the file's Properties, Digital Signatures tab.
- Certificates are valid for three days, so the signature check relies on the timestamp countersignature. A file without one is a failure.
- **Clean Windows PC check** (once before the first signed release, again after any change to the signing flow): download the
  player zip from the draft in a browser so it carries the Mark-of-the-Web, extract it with Explorer, start `EAWR.exe`, and
  record what SmartScreen says (publisher shown or "Unknown publisher"), the Digital Signatures tab, and the same with Smart App
  Control on. SmartScreen reputation builds with download history, so a new release can still ask for one confirmation.

### Credentials and rules

- Nothing secret is in the repository, in issues, in logs or in `out/`. Azure account, profile, tenant and client values live as
  GitHub environment variables, not in files. `sign_release.py` passes the access token to `jsign` through the environment only.
- The workflow runs only from `main`, only on `workflow_dispatch`, only on the dedicated runner. No hosted runner minutes are used.
  What enforces it: (1) the `release-signing` environment allows deployments from `main` only (repository setting; this is the
  enforcement against a workflow file copied to another branch and edited); (2) a job guard on the signing host, which the runner
  runs before every job and which refuses anything but this workflow, from `main`, on `workflow_dispatch`, in this repository
  (`tools/release/signing_host/job-guard.sh`); (3) a job-level condition and a first step in the workflow, which only protect
  against a mistake, since an edited copy brings its own version of them.
- The account has one certificate profile (the real, Public Trust one). The pipeline test (`mode=test` of the workflow) signs a
  throwaway `eawr-signing-test.exe` with it, never a release artifact; that signature is real and timestamped.
- A change to who may sign, which profile is used or the target list is a reviewed change to the files named above.
- A signed manifest (the updater design's option B) is a separate decision: the manifest keeps its reserved empty `signature`
  until the updater that reads it exists.
