# Game editions and their folders

`eawr/mods/game_layout.hpp` finds the parts of one Forces of Corruption installation. It reads folders only: no
registry, no writes. The launcher, the mod manager and the viewer use it; the developer tools expect the Steam folders.

| Edition | Forces of Corruption | Base game | Game program |
|---|---|---|---|
| Steam | `<root>/corruption` | `<root>/GameData` | `corruption/StarWarsG.exe` (64-bit) |
| GOG | `<root>/EAWX` | `<root>/GameData` | `EAWX/swfoc.exe` (32-bit) |
| Disc, Gold Pack (2007) | a folder of its own | `GameData` in another folder | `swfoc.exe` (32-bit) |

| ID | Rule | Evidence |
|---|---|---|
| GE-01 | The player may pick the root or either game's folder; each gives the same layout. | project choice |
| GE-02 | The base game is the `GameData` folder beside the Forces of Corruption folder. Only when there is none is another place tried. | Debug build: the base game's folder is looked for beside the program first, then at the installed path in the registry. Assumed the same for the 2007 program, which was not run. |
| GE-03 | Then come the disc's own neighbour folder `Star Wars Empire at War` and the caller's candidates (registry entries), in order. A base folder the player named is used or refused, never replaced. | GE-02; the order inside this step is a project choice |
| GE-04 | A Steam install without `GameData` is incomplete: no other base game is used. | project choice |
| GE-05 | `swfoc.exe` counts only without a `StarWarsG.exe` beside it, and never in a folder named `corruption`. The Steam folder holds both, and its `swfoc.exe` is a crash reporter, not the game. | the files of the three editions; version resources of the Steam files |
| GE-06 | A `goggame-*.info` file in the root tells GOG from a disc install that has both games in one root. It only changes the name shown. | GOG installer contents |
| GE-07 | A game root that was chosen before gives the two folders to mount. A root with `corruption/Data` is taken as it stands. | project choice: Steam installs stay as they were |
| GE-08 | The launcher also looks at `ExePath` and `InstallPath` under `SOFTWARE\LucasArts\Star Wars Empire at War\1.0` and `SOFTWARE\LucasArts\Star Wars Empire at War Forces of Corruption\1.0`, in both registry views. An entry counts only when a complete game is there. | the disc and GOG installers write these keys |
| GE-09 | The disc's two folders need not be neighbours. Then the launcher takes the base game from the registry or asks for it, remembers it as `base_root`, and passes it on as `--eawr-base-root`. | project choice |
| GE-10 | A profile's `launch.game_data`, or `--game-data` for a start without that choice, says which of the game's own files to use. `installed`: what is there. `shared`: the files every edition has ([SHF-01](vfs.md)), passed on as `--eawr-shared-files`. `steam-patch`: a GOG or disc game uses the `Patch2.meg` and `64Patch.meg` of a Steam installation ([SPA-01](vfs.md)), passed on as `--eawr-steam-patches`; an installation that has them itself needs nothing. A choice that cannot be used stops the start. | project choice: with other files the game data would change unnoticed |
| GE-11 | The Steam installation for `steam-patch` is the remembered one (`--steam-patches <folder>`, stored as `steam_patches`), else the first one found that has the four archives. | project choice |

The four interface fonts come out of the game program. A program EAWR does not know by its SHA-256 is accepted when it holds
exactly the fonts of the known Steam program (`src/presentation/ui/font_extract.cpp`); the GOG and disc programs do.

After the folders are found, every edition takes the same code path: the same data gives the same game. An install without
the files Steam added later has the older values of those files.

**Limit:** on Windows, movies need the game's 64-bit `bink2w64.dll`. The GOG and disc editions have only a 32-bit
`binkw32.dll`, so their movies are skipped.

Checked by `mods_game_layout_contracts` and `launcher_editions_contracts` on made-up folders, and by hand on a Steam install and on the unpacked GOG
installer. An installed disc edition was not available.
