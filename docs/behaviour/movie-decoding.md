# Movie decoding

How the viewer turns the game's Bink 1 movies into pictures and sound. Where a movie is shown is described elsewhere:
startup movies in [front-end-shell.md](front-end-shell.md) (FES-16), HUD movies and holograms in
[hud-movies.md](../ui/hud-movies.md), the credits in [credits-roll.md](credits-roll.md).
The decoder library is `apps/movie_decoder/` with FFmpeg's Bink parts
([README](../../third_party/ffmpeg/README.md)); the viewer side is `apps/viewer/src/movie_library.cpp` and
`src/presentation/godot/ui/movie_convert.cpp`. Contract cases are in `tests/ui/movie_library_tests.cpp`.

| Rule | Behaviour | Evidence | Ours |
|---|---|---|---|
| HMV-01 | A picture is limited-range BT.601. The half-size colour planes are enlarged with each colour sample centred between its four pixels: a pixel takes the mean of the four nearest samples, weighted 9:3:3:1, and the edge samples repeat outside the picture. Alpha is taken as stored; a movie without an alpha plane is opaque. | compared with the game's own Bink DLL, frame by frame, on the player's files (50 movies, 28873 frames): alpha identical, no colour value more than 2 of 255 apart | Applied. |
| HMV-02 | The first sound track becomes 16-bit samples, rounded to the nearest step and held inside the range. | compared with the game's own Bink DLL, sample by sample, on the player's files (12 movies with sound): at most 1 of 32768 apart, except a few samples at the loudest peaks of four full-screen movies, which this build does not play; probably the DLL limits them at another point. Our track is 1000 to 3500 samples longer at its end, under 40 ms | Applied. |
| HMV-03 | Project choice: a movie is played by the first way that works: the movie decoder library beside the viewer's own library, the player's own Bink DLL in the helper process (Windows; [SHP-15](shader-helper.md)), the converted movie cache. The startup movies, HUD movies and holograms, story movies in the panel and the credits all use this order. The library is loaded from that one folder only and checked by its interface number, not by a checksum, so a player may replace the FFmpeg libraries. `EAWR_MOVIE_DECODER` set to `library`, `helper` or `cache` allows only that way (a developer switch for comparisons). The log names the ways once, before the first movie (`EAWR movies: ...`), with the decoder's version or the reason why the library is missing. | project | Applied. When no way works, a HUD movie leaves the portrait empty with the load note `EAWR-LOAD-1237`, and speech and gameplay go on. |
| HMV-04 | Project choice: limits. Only Bink 1 (`BIKi`) movies of at most 256 MB and 1920 x 1088 pixels are opened; the library decodes on the movie's own thread and reads only the bytes it was given. A damaged movie ends with an error. | project | Applied. |

## Not in this build

- Movies over 256 MB (two cutscenes of mods) and the full-screen cutscene player.
