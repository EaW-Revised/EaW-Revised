# FFmpeg source and replacement

This software uses libraries from the FFmpeg project under the LGPLv2.1.

Every package with the movie decoder carries the complete, unmodified source of FFmpeg 8.1.4 as
`sources/ffmpeg-8.1.4.tar.xz`, SHA-256 `8155bdaf6640bfcec206d543a152832d1737a225eb64edf7d9e4f912f0f04bac`.
The original is at <https://ffmpeg.org/releases/ffmpeg-8.1.4.tar.xz>. `licenses/ffmpeg/BUILD.txt` in the package names
the compiler and the commands, with every configure option, that build the libraries from that archive. The licence is
`licenses/ffmpeg/COPYING.LGPLv2.1` (<https://www.gnu.org/licenses/old-licenses/lgpl-2.1.html>).

The three FFmpeg libraries (`avcodec-eawr`, `avformat-eawr`, `avutil-eawr`) are separate files. You may change them and
replace them with your own build of the same major versions and names. The game checks the interface number of
`eawr_movie` and no checksum of any of these files. Reverse engineering EAWR to debug changes to the FFmpeg
libraries is permitted.
