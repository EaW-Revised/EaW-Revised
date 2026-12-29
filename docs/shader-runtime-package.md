# Shader compiler package

The Windows x64 distribution is pinned in
[`third_party/shader_runtime/lock.json`](../third_party/shader_runtime/lock.json).
The package uses separate vkd3d 2.1 and SPIRV-Cross
`vulkan-sdk-1.3.290.0` DLLs, vkd3d with our
[patch](../third_party/shader_runtime/sources/vkd3d-2.1.patch) and SPIRV-Cross unmodified, through their public C exports. The latter exposes C
ABI 0.61.0. No import library, private compiler representation or CLI output is
an application interface. The package has no player-time downloader.

Shader translation is on by default on Windows
([which surfaces](behaviour/shader-activation.md)). The libraries read a mod's
compiled effects in [a process of their own](behaviour/shader-helper.md), never in
the game, and only after our own checks. A missing, replaced, incomplete or
mismatched package leaves our own shaders in charge, with one line in the log
(SAC-41). Developer builds compile and run without the optional
package or upstream development headers. The normal build never fetches it.

## Offline build and verification

Maintainers fetch only the exact source URLs in the lock and verify their
SHA-256 values before extracting/building. No floating source fetch belongs in
CI. Both libraries are built on the supervised Linux CPU host through its normal
build queue; no private machine is needed. They are built with the same linker
settings as our own programs.

[`build_vkd3d.sh`](../tools/shader_runtime_package/build_vkd3d.sh) builds the
vkd3d shader library. It accepts the verified vkd3d, SPIRV-Headers
and Vulkan-Headers archives, our patch, a toolchain directory, an output directory, the
slot helper and the queue helper. It uses MinGW-w64 9.3 win32/SEH, two compiler
jobs and `SOURCE_DATE_EPOCH=0`, and links the compiler's support library in, so
the package has no separate GCC runtime DLL. The library carries no time stamp.

The toolchain directory holds these Ubuntu 20.04 (`focal`) packages from
`http://archive.ubuntu.com/ubuntu/pool/`, unpacked with `dpkg-deb -x`; nothing
is installed. Check them against the signed release index or the SHA-256 values
here (the lock records the same list):

| Package | Version | SHA-256 |
|---|---|---|
| `gcc-mingw-w64-x86-64` | 9.3.0-7ubuntu1+22~exp1ubuntu4 | `2ead4dc0732b85bcdc7fe90f75b4a25a00803f9c733af936cdaa88b8f2687d19` |
| `gcc-mingw-w64-base` | 9.3.0-7ubuntu1+22~exp1ubuntu4 | `1b6015f0130286d2d76db295f52bd30b7e3b525e74798080fcc583c49b38923f` |
| `binutils-mingw-w64-x86-64` | 2.34-5ubuntu1+8.8 | `0cbc1590f9239ad7dea400de3c2e9911ba33007e8fb55194411e41912ff72af4` |
| `mingw-w64-x86-64-dev` | 7.0.0-2 | `8f528f71789b392bfdc44ef5b0ad5978f060ef7ba69fcd52d196de32b3d64048` |
| `mingw-w64-common` | 7.0.0-2 | `d6572bd0e517d2582c5cb3384262c03eac2521d35a08f08bffe8da0511aec300` |
| `bison` | 2:3.5.1+dfsg-1 | `b7898a7130a1f2f0ef85a43e5b81d977ceb3d9bf5af434eaac5d186b4d87b3f8` |
| `flex` | 2.6.4-6.2 | `67e2b65dcfdcb6f50b2a78bbf41c9a7fe5f9659017fb33b81bfb824fbdd23111` |
| `m4` | 1.4.18-4 | `1ffa955ebb58829f3ab0debf7ad57b150887f6a44769edbaef68b8da9d95f306` |
| `libjson-perl` | 4.02000-2 | `11b8e29dc27585e789a9038618a21d6414935f2bb3511972b7582d5af8ba3a01` |
| `libsigsegv2` | 2.12-2 | `58279e0a8af9cc299d7195f4b5dc1922f4b0779c1166d3715b335944102f9f7e` |
| `libisl22` | 0.22.1-1 | `67cadab06a50a29cde11c1c1d02847afbae6f0465686481c9106577777b88a44` |

[`build_cross.sh`](../tools/shader_runtime_package/build_cross.sh) builds the
unmodified SPIRV-Cross shared C API on the supervised Linux CPU host using its
existing FIFO slot helper and queue helper. It accepts a previously verified
archive, output directory, slot helper and queue helper. It uses MinGW-w64
13.2 win32/SEH, CMake 3.28.3 and Ninja 1.11.1, two compiler jobs, Release,
`SOURCE_DATE_EPOCH=0`, GLSL only, exceptions enabled, shared C API enabled,
and static GCC/C++ runtimes within this separate DLL. Static SPIRV-Cross
libraries, the CLI and unused target backends are disabled. The exact compiler
and linker executable hashes and distribution versions are recorded in the
lock. The library in the package is the one built at commit 4d18912be0, and the
lock keeps the hash of the script as it was there. Later changes to the script
add the memory limit and its messages; the compiler and linker options are the
same. The queue helper of both scripts is `tools/offload/build_queue.py`.
The patch is the only change to an upstream source: with it vkd3d accepts more forms of
effect files and refuses damaged ones. It is part of the package (`sources/`), and a new one
needs the package tests, the same stored translations for the stock game and Remake, and a new
lock. Build outputs and logs stay external.

Arrange the DLLs, notices, original source archives, the patch and matching public headers
at the paths listed in the lock in an offline input directory. Assemble into a
fresh directory and verify it:

```text
python -m tools.shader_runtime_package.package --assemble <inputs> --stage <package>
python -m tools.shader_runtime_package.package --verify <package>
python -m tools.shader_runtime_package.abi_probe <package>
```

Verification compares every file, size and hash with the trusted source-tree
lock, refuses extras and symlinks, checks PE32+ x64 import tables against the
full declared closure and checks the publish manifest pin. Delay-loaded imports
are refused. The only external imports are Windows system DLLs; Windows system
files are never copied into the package. `abi_probe` uses invented shader input
and exercises version checks, compilation, SPIRV-Cross context/child ownership,
error storage, release and destruction without emitting shader text.

Set `EAWR_SHADER_RUNTIME_TEST_PACKAGE` to the offline package directory to add
the real ABI and relocated-install control to the Python package tests and the
registered `presentation_shader_runtime_package` native CTest. The native test
returns skip code 77 when that optional offline package is absent. On a
qualification lane, stage the verified offline package and pass its path in
this environment variable to that job; both real native and Python C ABI tests
must run. Use the staging directory's resolved direct local path if the host's
usual build base is a junction. The
ordinary C++ tests use invented DLL doubles to exercise disabled/missing,
integrity and ABI-mismatch refusals. Every successful or failed open owns its
module handles; vkd3d allocations go to vkd3d free functions, and all
SPIRV-Cross child objects/text belong to their context. Copy output needed after
free/release/destruction first. Never retain a function pointer past `close`.

The native loader hashes the trusted file list before any code is loaded. It
opens and pins every directory from the local drive root through the package
and its member directories, denying write/delete while checking that no
component is a link. A link is a reparse point whose tag stands for another name
(the name surrogate bit: symbolic link, junction, mount point), or whose tag
cannot be read. Other tags only mark who looks after a folder, such as the cloud
tags of OneDrive, and are let through. Windows hides these from most programs,
but not from all. If a folder has one, the final paths of the package folder and
of its files must be the expected ones too. A file of the package with any
reparse point is refused before it is read. A folder above the package that the account may
pass but not open, or that another program holds open for writing, is not
pinned. Its attributes are read instead, which needs no right to list it, and a
link is refused. After the package's files are opened they are read
again, and the final path that Windows gives for the opened package folder must
be the expected one, with `subst` drives and short names (8.3) resolved. While
the files are open, Windows renames none of the folders above them. The package's own folders and files have no such
exception. It derives the final DOS package path from the
guarded directory handle. Logical member identities retain forward slashes;
only the paths passed to Win32 use native separators. After loading each module,
it opens the loaded module's reported file and compares its volume serial and
file ID with the still-guarded, verified file; a mismatch unloads and refuses it.
File and ancestor guards cover the hash/load interval and are closed immediately
after all libraries load, and on every error path; module references remain
owned until close/destruction. The tests attempt an ancestor-to-junction swap
at the hash/load barrier and require it to be blocked before code can load.
It loads dependencies first from absolute paths, restricts imported-library
search to the DLL's package directory and System32, and refuses a different
already-loaded module with the same name. Reuse requires a module reference
already owned by this loader and the
same verified artifact hash: pathname equality cannot prove the contents of an
older mapped image after a filename replacement. Independent Runtime owners
retain separate module references. It does not search PATH, the working
directory or mod directories.

When another program holds one of the package's own folders open for writing, the loader tries once more after a quarter of a
second (one such wait for the whole package). After that the package is refused, with Windows error 32 in the reason.

This path check covers only the optional compiler package and its ancestors.
It does not inspect the game root or mod roots. A legitimate junction/symlink
above the compiler install is refused with a diagnostic that says which one it
is, for example `the folder 2 levels above the game's folder is a link
(junction/symlink)`. That refusal keeps the game usable through the
hand-adapter fallback ladder; it must not block startup or crash the game.
A refusal has one line in the log, with the policies `gaps` and `all`. For a
folder it says which one by its place and what the player can do. The line never
holds a path: players send their logs, and a path can hold an account's name.
Placing the compiler package on a direct local path permits translation without
changing a player's linked game/mod installation.

## Distribution and replacement

`tools/release/package_release.py --shader-runtime <package>` explicitly adds
the verified package to Windows viewer/player/Debug archives. Omitting that
argument preserves dependency-free developer/release packaging during this
integration phase. The player manifest records the package-manifest hash. The
source offer also sits beside the top-level third-party notices. The existing
project binary build-identity checks and private-symbol/temporary-file refusal
remain in force; no blanket third-party filename exception bypasses them.

What a player kit needs so that translation works in it (every cut takes the package unless it is told not to):

- **Size:** 14.3 MB unpacked, about 6.7 MB compressed. The two DLLs are 10.5 MB (vkd3d-shader 8.0, SPIRV-Cross 2.4); the two upstream source archives are 3.3 MB, the headers 0.3 MB and the licences 0.2 MB.
- **Licence files:** all part of the package: `ATTRIBUTION.md`, `SOURCE-OFFER.md`, `licenses/` (vkd3d LGPL text, copying and
  authors files; SPIRV-Cross, SPIRV-Headers and Vulkan-Headers licences; GCC and MinGW-w64 notices) and `sources/`. The packager
  also copies the source offer to the top of the player folder as `SHADER_RUNTIME_SOURCE-OFFER.md`.
- **Pinning:** every file's size and SHA-256 is in `third_party/shader_runtime/lock.json`. The packager refuses any other file
  set and records the manifest hash in the player manifest; the viewer hashes the files again before it loads them.
- **Place:** `<player>/shader-runtime` beside `<player>/godot`, the only folder the viewer looks in.
- **Helper program:** `EAWR.exe`, which the game starts a second time in its helper role. It loads the libraries; without it nothing
  new is translated ([the translator's own process](behaviour/shader-helper.md), SHP-10). A source tree and the graphics hosts use
  `project/common/eawr_shader_helper.exe`, which the viewer build makes.
- **Kit tooling:** `cut_kit.py` takes the package that fits the commit's lock from the folder `shaderRuntimeRoot`
  ([host paths](host-paths.md)), checks it, sends it to the package host and passes it on. Without a fitting package it refuses the
  cut. `--shader-runtime <folder>` names another folder, `--no-shader-runtime` cuts without the package. `finish_kit.py` compares
  every file with the lock and refuses a kit that lacks one, whose `EAWR.exe` does not offer the helper role for this kit, or that has the package although the cut
  did not name it. A new file of the package is one new entry in the lock.
- **Test runs on the graphics hosts:** `tools/rig/Invoke-RigViewer.ps1` and `Invoke-RigSuite.ps1` put the package of the checkout's lock
  beside the engine of the lane, taken from `shaderRuntimeRoot`, so every run draws as an installed game does. It is copied only when the lane
  holds none or another version, `rig.json` names it as `shaderPackage`, and a run fails when its viewer says that the translator cannot be
  used. `-WithoutShaderPackage` takes it away for a run that measures or compares our own shaders on purpose. A file is only ever removed
  when a known lock names it with that content; a folder with anything else in it is left alone and stops the run.
- **Signing:** `EAWR.exe` is signed, and `required_in_player` makes a release without it fail. The libraries stay unsigned in a public release, because a signature would change the pinned bytes.
  `config/signing-targets.json` names each of them under `never_sign`; a new library of the package needs its own line there.
- **Linux and macOS:** there is no package. The packager refuses the option for both, and the viewer reports the runtime as
  unavailable, so `gaps` and `off` draw the same there.

See the [source and replacement notice](../third_party/shader_runtime/SOURCE-OFFER.md).
For a rebuilt library, review its imports and licences, update the artifact
hashes/toolchain in a separate replacement lock and generate a matching identity
table using `package.py --lock <replacement-lock> --header <identities.hpp>`.
The shipping table is `third_party/shader_runtime/identities.hpp`; its exact lock
digest also appears in `tools/publish_scan/config.json`. Review all three
together for a shipping update. An application rebuilding for a local replacement
may instead supply its own trusted `RuntimeFile` table to `Runtime::open`.
Retain the public ABI version checks and LGPL replacement/debugging freedoms.
No signing key is required. An untrusted package cannot override its own hashes.

Only Windows x64 has a qualified artifact in this lock. Other platforms report
unavailable and retain hand adapters until their own artifact, closure and ABI
receipts are reviewed. This package does not qualify translated appearance,
source-effect parsing or battle-time activation.
