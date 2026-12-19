# FFmpeg (Bink parts only)

The optional movie decoder package plays the game's Bink 1 movies on Windows, Linux and macOS with
FFmpeg 8.1.4, unmodified. Nothing of FFmpeg is stored in this repository and a normal build does not need it:
the viewer looks for the package's library in its own `bin` folder at run time and plays movies the older ways
without it (HMV-03 in [movie-decoding.md](../../docs/behaviour/movie-decoding.md)).

- **Pin:** [`lock.json`](lock.json) names the source archive, its SHA-256
  `8155bdaf6640bfcec206d543a152832d1737a225eb64edf7d9e4f912f0f04bac`, the options of FFmpeg's configure script, the
  enabled parts and the library names for each system.
- **Parts:** the video decoder `bink`, the sound decoders `binkaudio_dct` and `binkaudio_rdft` and the file reader
  `bink`. No network, no file access of its own, no programs, no outside libraries, no GPL or non-free part.
- **Our side:** `apps/movie_decoder/` (`eawr_movie`; GPL-3.0-or-later, like the rest of the project) is the only code
  that uses FFmpeg's headers. It is built together with FFmpeg and links its three shared libraries.

## Build

```sh
python3 tools/ffmpeg_package/package.py --build <new folder> --platform linux-x64
python3 tools/ffmpeg_package/package.py --verify <folder>
```

`--platform` is `linux-x64` (built on Linux), `macos-arm64` (built on a Mac) or `windows-x64` (built on Linux with clang-cl;
`--windows-sdk` names an xwin folder with `crt/` and `sdk/`). The script needs `make` and a C compiler. It downloads the
pinned archive, refuses any other bytes, builds, and stops unless the libraries report "LGPL version 2.1 or later", hold
exactly the parts above and need no library outside the package and the system's own. It builds twice and names every
file that differs between the two; `--once` skips the second build.

The folder it writes:

| Path | Content |
|---|---|
| `bin/` | `eawr_movie` and the three FFmpeg libraries |
| `licenses/ffmpeg/` | the LGPL text, FFmpeg's licence file, the authors of the used source files, the compiler and build commands, and the source offer |
| `sources/ffmpeg-8.1.4.tar.xz` | the unmodified source archive |
| `manifest.json` | size and SHA-256 of every file |

`tools/release/package_release.py --movie-decoder <folder>` and `apps/viewer/tools/export_package.py --movie-decoder
<folder>` put it into a package: the libraries beside the viewer's own, the licences under `licenses/ffmpeg/` and the
archive under `sources/`. In the macOS app (`--platform macos-arm64`, with `--launcher`) these are
`Contents/Resources/project/bin`, `Contents/Resources/licenses/ffmpeg/` and `Contents/Resources/sources/`, and the packager checks
that each library has a valid code signature (the linker's ad hoc one). `package_cross.py --movie-decoder` (Windows or Linux
player) and `cut_kit.py --movie-decoder` (Windows player) pass it on; each takes the package of the player's own system. A
`--public` package without it is made with a warning.

See the [source offer](SOURCE-OFFER.md) for the source and how to replace the libraries.
