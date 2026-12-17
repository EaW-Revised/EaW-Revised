# Game editions and their folders

`eawr/mods/game_layout.hpp` finds the parts of one Forces of Corruption installation. It reads folders only: no
registry, no writes. Nothing calls it yet; the launcher, the viewer and the tools still expect the Steam folders.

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

Checked by `mods_game_layout_contracts` on made-up folders, and by hand on a Steam install and on the unpacked GOG
installer. An installed disc edition was not available.
