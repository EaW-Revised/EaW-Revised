# Patched Godot engine (EAWR fork)

We pin Godot 4.7.2-stable (`apps/viewer/dependencies.json`). To ship the Separate render thread
(`rendering/driver/threads/thread_model` = 2) we carry upstream fixes that are not in a stable release yet.
Separate is the game's only mode (`apps/viewer/project/project.godot`); the launcher and the player zip have no option for another. Anything that runs the
official (unpatched) 4.7.2 exe, such as the rig by default and `play-demo`, passes `--render-thread safe`.
The source lives in a public fork, not in this repository; nothing here is built by CMake.

- Fork: https://github.com/Thom-Ernst/godot (public, Issues off, Actions disabled: keep it so).
- `master` is a pure mirror of `godotengine/godot`, no commits of ours.
- `eawr/4.7.2-stable` is cut from tag `4.7.2-stable` (`ed1daf0bf001b61586d9930840f2f1394092c079`) with one commit per
  upstream fix. Each commit message names the upstream PR/issue and says "drop when upstream merges".
- We post nothing on `godotengine/godot` (no PRs, comments or issues). MIT notices stay in the fork; the game bundle
  ships the attribution.

## Carried patches

| Commit | Upstream | What it fixes |
|---|---|---|
| `5fc215c1e8abe37f98dbf92efc283f3befb05ea0` | [Godot PR 123391](https://github.com/godotengine/godot/pull/123391) (open) | Quit with the Separate render thread: `RenderingDevice::finalize()` ran on the main thread after the render worker stopped ("This function (finalize) can only be called from the render thread", 2 leaked ObjectDB instances, a driver crash in [Godot issue 124799](https://github.com/godotengine/godot/issues/124799)). Issues [Godot issue 119000](https://github.com/godotengine/godot/issues/119000), Godot issue 124799. |
| `fad06b57944fbf17833fe3c65dc9ff1d7446c639` | none (EAWR-authored) for [Godot issue 122206](https://github.com/godotengine/godot/issues/122206) | `RenderingServerDefault::texture_2d_update` queues an `Image::duplicate()` snapshot instead of the caller's Image, so the render thread never reads an Image the text server is still writing (`_texture_2d_update`: `p_image.is_null() \|\| p_image->is_empty()`). Not an upstream fix; drop when upstream fixes Godot issue 122206. |
| `5b733a90f6516916dc19d530ecdd433fdd0bc4ee` | none (EAWR-authored, owner decision 2026-11-10, "B1") | `RESPV_ENABLED` 1 -> 0 in `drivers/vulkan/rendering_device_driver_vulkan.cpp`: re-spirv off, so the driver no longer keeps a retained copy of every shader's SPIR-V (about 2.35 GB less private memory in the PF measurement). Not an upstream fix. |
| `25ce7fc62d2b4b3518bf9e21dbb653f7ae2da6b8` | none (EAWR-authored) | AMD, Vulkan: one barrier between the depth pre-pass and the first directional shadow pass of a frame (`ALL_COMMANDS` to `ALL_COMMANDS`, depth/stencil write to read and write, no image or buffer barrier). Without it the GPU can hang inside the shadow draw lists on RDNA3 with the Windows driver; the engine's own synchronisation is valid, so this works around the driver. Vendor 0x1002 only, D3D12 untouched, on by default, `--no-amd-prepass-barrier` turns it off. Drop when the driver is fixed. Not an upstream fix. |
| `b6a8724697edec8a0a329e9d777962b1b16a02f4` | none (EAWR-authored) | Vulkan: the engine draws to the window with the size of the pictures it made for it. With the Separate render thread the window could change its size while those pictures were made; the framebuffers, the render area and the resize flag then used the new size, and drawing past the edge of a picture lost the graphics card on NVIDIA. A window that changed meanwhile stays marked for another resize. D3D12 untouched. Drop when upstream uses the extent of the swap chain. Not an upstream fix. |
| `b664db5616d87889cb3a5d57585b14f938779bc0` | none (EAWR-authored, owner decision 2026-12-29) | Vulkan: the pipeline cache file that is read at start is no longer kept in memory once the driver has taken it (256 to 292 MiB less private memory in the measured battles with the trial build). All drivers: each process saves the cache through a temporary file of its own, which replaces the old file only when it is complete, so two game windows cannot damage it. Windows: renaming over a file on the same volume replaces it in one step. Drop when upstream frees the loaded data and saves it this way. Not an upstream fix. |

Godot issue 122206 has no upstream fix PR as of 2026-10-24.

## Shipped runtime

The player and debug archives bundle the patched exe, not the official one (owner-delegated switch, 2026-10-24). On Windows it is the editor
build of fork commit `b664db561` (`--version`: `4.7.2.stable.eawr.b664db561`; previous pin `b6a872469`, the window resize pin of 2026-12-28), built with MSVC and `lto=full`
(`python tools/offload/godot_build.py --sha b664db5616d87889cb3a5d57585b14f938779bc0 --label pipeline-cache-free --scons-extra lto=full`).
The Linux and macOS builds are still those of `5b733a90f`: they were not rebuilt for the barrier, the resize fix and the cache file.
The official exe is MinGW with LTO; the MSVC `lto=full` build matched it in Safe mode on two GPU hosts (PF engine-4 parity),
the MSVC build without LTO did not. The Windows assets live on the fork release `eawr-4.7.2-b664db561`
(https://github.com/Thom-Ernst/godot/releases/tag/eawr-4.7.2-b664db561): `Godot_v4.7.2-stable-eawr-b664db561_win64.exe.zip`
(the GUI exe, named `Godot_v4.7.2-stable_win64.exe` inside), `..._win64_console.exe.zip`, `SHA512-SUMS.txt`, `SHA256-SUMS.txt`.
Three pins change together with any new build: SHA-512 of the zip in `tools/release/fetch_pinned_godot.ps1`, SHA-256 of the exe in
`tools/release/package_release.py`, the identity in `apps/viewer/tools/export_package.py` (which still accepts the stock official
identity so the viewer export and probes keep working with the official exe). The remote-run harness (`tools/remote_godot`) keeps
its stock pin. Attribution: `THIRD_PARTY_NOTICES.md` and the bundled Godot `LICENSE.txt`/`COPYRIGHT.txt`.

## Building

`python tools/offload/godot_build.py --sha <fork commit> --label <name>` builds the Windows x86_64 editor with scons and MSVC
on a pool CPU host (it waits as a queue ticket and holds one build slot) and stores the exe, console exe, PDB, `build.log` and
`manifest.json` (source URL, branch, commit, flags, compiler, SHA-256) under
`<reference-dir>/godot-patched/<label>/<sha12>/` (the maintainer's reference directory). Binaries are never committed. On the build host the tree
`<base>\godot-build\src` is kept for incremental builds; delete it by hand when the disk is short.

Official release options come from `godotengine/godot-build-scripts` (`build-windows/build.sh`): `production=yes
debug_symbols=yes separate_debug_symbols=yes debug_paths_relative=yes use_mingw=yes d3d12=yes` plus the ANGLE, Mesa and
AccessKit SDK paths. We use the same options with MSVC instead of MinGW; the manifest records the difference.

## Moving to a new upstream version

```
git remote add upstream https://github.com/godotengine/godot
git fetch upstream --tags
git checkout -b eawr/<new-version> <new-tag>
git cherry-pick <our commits that upstream has not shipped yet>
```

Drop a commit when the pinned release contains its upstream fix (check `git merge-base --is-ancestor <upstream sha> <tag>`
or read the release notes); the table above and `apps/viewer/dependencies.json` change in the same PR.
