# Retail console commands (debug build)

What the original game's debug console offers, command by command, and where our own console stands. The names came from a
community list of 159 command names, used only as a list of names to look up; the behaviour below is written from our own read of
the FoC debug build, in our own words. The debug build is read-only evidence here (comparison only); this note changes no code.

## Applicability

- Build: the FoC debug build, read statically (no live run). Source tag on every row: `debug build` (Strong: a code read, not yet seen in a capture).
- Bounded question: which console commands exist, what arguments they take, in which game mode they act, what they need, what a player or tester
  sees, and whether our console (`docs/registries/console-verbs.json`, `docs/console-guide.md`, main `0b4989eae`) has an equivalent.
- Out of scope: the debug hot keys that `DebugKeys` enables, the retail (non-debug) build's console, how each effect is implemented.
- Status in ours: **have** = a verb with the same effect; **partial** = a verb covers part of it; **missing** = no verb yet;
  **never** = no counterpart in our engine (graphics-driver, memory, platform or retail-internal) or a no-op in the original.
  A menu or option that does the same job still counts as **missing** here, because only console verbs are compared.
- Naming: our names stay; the retail names below become aliases when a command is implemented, so a player can type either.

## How the console works

| Rule | Behaviour | Source |
|---|---|---|
| RCC-M01 | The console opens and closes with the backquote key (the key left of 1 on a US layout); Esc also closes it, and Esc first clears a recalled history line. While open, Up and Down walk through the lines already entered (wrapping around). It is on the debug layer and runs in menus and in game. | debug build |
| RCC-M02 | Every command is registered unconditionally at start-up. There is no cheat flag, no debug-key requirement (apart from `DebugKeys` itself) and no multiplayer gate: a command that does not suit the current mode does nothing, or prints a one-line refusal. | debug build |
| RCC-M03 | Matching is by the first word, case-insensitive, **as a prefix** of a command name. One match runs; two or more matches print a "name collision, use more letters" line and run nothing; no match prints "unrecognized". Because an exact name still counts as a prefix of any longer name, five commands cannot be typed in full while their longer sibling exists: `space` (`SpaceFindPath`), `Bomb` (`bombard`), `RenderWater` (`RenderWaterLOD`), `fast` (`fastcorrupt`) and `lua` (`luadebug`). Read statically; a live check is open. | debug build |
| RCC-M04 | `?` alone lists every command name, wrapped to the console width. `<command> ?` prints that command's one-line help instead of running it. | debug build |
| RCC-M05 | Everything after the first word is handed to the command as one string. Each command splits it on spaces itself. Numbers are read leniently (text that is not a number reads as 0), so a typo usually runs the command with 0 rather than refusing. | debug build |
| RCC-M06 | A text file of commands runs line by line at start-up (`ConsoleCommands.txt` in the game folder, or the file named on the command line) and on demand through `exec <file>`. Blank lines and lines starting with a dash are skipped; a missing file prints an error. | debug build |
| RCC-M07 | Most commands act on the machine that typed them. The `peer` prefix wraps the rest of the line in a synchronized event so every peer runs it at the same moment. Without it, a state-changing command in a multiplayer game is not coordinated (ours are always orders, so they are). | debug build |
| RCC-M08 | Output goes to the console area on screen. Several commands (the `$` listing, `PCV` query, `SuspendAI`, the dumps) write to the debug log only and print nothing on screen. | debug build |

## Commands

One row per command (159 rows: the 159 listed names). Group names follow the community list. "Works in" is what the command checks;
"any" means the command itself does not check the mode, not that its effect makes sense everywhere.


### Debug window

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-001 | `DW` | none | any | none | Opens the separate operating-system debug window (a tree view of the diagnostics nodes, mirroring the AI diagnostics tree) or closes it if open. | debug build | never (no OS window; the AI view is proposed as console pages) |

### General

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-002 | `players` | optional 0-2 | any | none | Cycles an on-screen player list through three display states (0 off); a number picks the state directly. | debug build | missing |
| RCC-003 | `Quit` | none | any | none | Ends the application at once. | debug build | missing (menu exit only) |
| RCC-004 | `FPS` | none | any | none | Toggles an on-screen frame rate readout and prints the new state. | debug build | have (`fps` (the F3 overlay)) |
| RCC-005 | `space` | none | any | none | Registered, but the handler does nothing in the debug build (empty body). | debug build | never (no effect in retail) |
| RCC-006 | `endgame` | optional number (default 0) | tactical battle of a campaign | a running campaign battle | Ends the current space or land battle on the spot and returns to the galaxy map. The number is passed on as the battle result slot (default 0); it is read as the winning side, inferred from use. Outside a campaign battle an internal check fires. | debug build | partial (`endbattle [faction]` and its alias `endgame` name a playing slot in space battles and single-player land skirmishes, default to the local player and have no galaxy return) |
| RCC-007 | `loadmap` | optional map file name | any (menu closes) | none | With no name opens the map-selection dialog; with a name stops the current game, resets players, starts a fresh land skirmish and loads that map file from the maps folder, then closes the console and any open main menu. | debug build | missing (skirmish start via the menu only) |
| RCC-008 | `fs` | none | any | none | Toggles windowed and full-screen mode, then resets the mouse pointer and rebuilds the interface graphics. | debug build | missing (Options > Video) |
| RCC-009 | `mouse` | none | any | none | Toggles between the hardware cursor and a software-drawn cursor and prints which is active. | debug build | never (graphics-driver specific) |
| RCC-010 | `Lang` | language code (ENG GER FRE SPA ITA RUS POL) | any | none | Switches the runtime language: reloads the text file, audio and movie languages, rebuilds the interface, and re-opens the main menu if it was showing. An unknown code prints the usage line. | debug build | missing (language is a launch setting) |
| RCC-011 | `ReloadShaders` | none | any | none | Forces every shader to reload and prints a confirmation. | debug build | never (graphics-driver specific) |
| RCC-012 | `ignoreasserts` | none | any | none | Toggles automatic dismissal of failed internal checks. | debug build | never (no retail assert dialog) |
| RCC-013 | `DebugKeys` | none | any | none | Toggles the debug hot keys (speed modifiers, quick campaign and map loads, kill keys) and prints the state. The keys themselves are not commands and are not covered here. | debug build | never (no debug hot keys) |

### Tactical battle

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-014 | `$` | optional whole number | any | none | With a number adds that many credits (negative subtracts) to the local player; in a multiplayer game it adds to every controllable player. Plays the button click. With no number it only writes each player's index, id, faction and credits to the debug log. | debug build | partial (in space battles and single-player land skirmishes, `$ <amount> [faction]` aliases `money` and changes one player's credits, defaulting to yours. Use `balance` for the listing.) |
| RCC-015 | `switch_player` | none | any (meant for replay playback) | none | Swaps which side the local player views as, then refreshes object visibility. | debug build | missing (replays are watch-only) |
| RCC-016 | `kill` | none | tactical, selection | selected units | Destroys every selected unit of the local player through ordinary damage (a one-million point debug cheat hit, no attacker), so normal death effects play. | debug build | have (`kill [target] [-silent]` in space battles, `kill [target]` in single-player land skirmishes). Ours also takes a visible unit of any owner by its id, and credits the kill to the typing player |
| RCC-017 | `flystop` | none | space battle | selected ships | Orders all selected ships to a full stop (the fly-stop state). Ignored outside a space battle. | debug build | missing |
| RCC-018 | `cam` | none | tactical | a tactical camera | Toggles the lock on tactical camera movement (locked = the camera cannot be moved). | debug build | missing |
| RCC-019 | `CeaseFire` | none | tactical | none | Toggles a global switch that stops all weapons firing (default off) by flipping both the weapon behaviours and the hardpoint firing flags together; plays the click. | debug build | partial (`ceasefire [on|off]` in space battles and single-player land skirmishes. Firing changes on the next tick. Shots in flight continue.) |
| RCC-020 | `ObjectsDamaged` | none | any | none | Toggles whether objects take damage at all (default on) and prints the new state; plays the click. | debug build | partial (`damage [on|off]` (`ObjectsDamaged`) in space battles and single-player land skirmishes. Impacts read the setting from the start of the tick. In space it also covers scripted damage and `kill`. Galactic support remains separate.) |
| RCC-021 | `squad` | none | tactical | selected units | Groups the local player's current selection into one new team in the active game mode. Takes no arguments and prints nothing. | debug build | missing |
| RCC-022 | `autoresolve` | none | tactical battle (space or land) | a tactical battle | Runs the strategic auto-resolve on the current battle and hands the result back through the normal retreat or end-of-battle path. Does nothing in other modes. | debug build | missing |
| RCC-023 | `DeadEye` | none | tactical | none | Toggles a global accurate-fire mode for weapons (per its own help text; default off); plays the click. | debug build | missing |
| RCC-024 | `FightersPreserveZ` | none | space | none | Toggles whether idle or travelling fighters keep to one flat plane (per its help text). | debug build | missing |
| RCC-025 | `Teleport` | none | tactical | none | Toggles instant-move mode in the play interface: move orders place units at the target at once. | debug build | missing |
| RCC-026 | `SuspendMovement` | none | tactical | selected units | For each selected unit that has movement: pauses its movement if running, resumes it if paused. | debug build | missing |
| RCC-027 | `ResetMovement` | none | tactical | none | Clears the movement coordination and collision state, then for every unit with movement resets its movement state and empties its path stack. A recovery tool for stuck units. | debug build | missing |
| RCC-028 | `Bomb` | none | land battle | cursor on terrain | Calls a bombing run at the terrain point under the last mouse position, sent as a synchronized event so every peer sees it. | debug build | missing |
| RCC-029 | `ToggleHide` | none | tactical | selected units | Hides or shows the models of the selected units (a per-unit toggle). | debug build | missing |
| RCC-030 | `removeunit` | unit type name | tactical | none | Finds the first object whose original type is the named type (any owner) and destroys it; only one object is removed per call. Logs a story-style removal line. | debug build | partial (`remove <type>` (`removeunit`): space battles only, silent removal like `kill -silent`, by the original type, a squadron with its craft and a carrier with its passengers; only types the console can spawn are named) |
| RCC-031 | `spawnunit` | unit type name, optional faction | tactical (not the galaxy map) | cursor on terrain | Places a company of that type at the cursor for the named faction (default: you) and stays armed: each click places more, right-click turns it off. On the galaxy map it refuses. | debug build | partial (typed `spawn` in space and one eligible company or fixed-pad result per command in local land skirmishes, no armed clicks). The land viewer also offers mounted mobile companies beyond the starting forces and build menus, including eligible heroes. Each physical member needs a drawable model. A hero with a verified vehicle rides as its noncombat passenger (LC-43a). The stock Naboo case requires Tab completion of `su General_Veers_Team` at tech level one and a locally owned `Veers_AT_AT_Walker` carrying `General_Veers` after placement. The project rule for `su` keeps placement and population checks, leaves paid ownership, prerequisites, limits, queues and reserves unchanged, and disallows capture influence and garrison use. A supported completed structure needs a clear pad (no sight of it is needed) owned by the requested player and offering that result. The child occupies the pad until destruction and cannot be sold. It takes any type name: a type without `Company_Units` is placed as one object at the nearest free point, and a company places every listed member, whatever its `Stay_In_Transport_During_Ground_Battle` flag; the only refusal is a type with no land model (debug build, static read of the command and its placement call). In space a type that names no space model creates nothing either (debug build, seen on the Remake chain with a variant whose base no layer defines). Ours refuses such a type, and asks a hero company for the ship it deploys as (WHE-49) and a squadron for its craft. The original also creates nothing when the content does not hold the named model file (debug build, seen on the Remake chain with two types, 2026-12-23), and ours refuses that too. A variant without its base that does name a present model is RCC-031b. Ours also offers loose mobile bodies, those members and structures on open ground; mobile bodies take the first free spot of the original's search (RCC-031a), structures still refuse an occupied point. A structure needs Clear passability (the original's cell test without a mover) under its whole footprint; the original tests the centre cell and the model bounds of other objects. A structure works for its owner like a bought one: income, population room, prevention radius, healing and abilities. A company whose card cannot be bought is offered too. Not offered: unfinished `UC_` objects, build pads, reinforcement points, structures that respawn and those whose starting units a map script releases. Missing: the bonus a structure gives to others, when its type is neither on the map nor on a pad menu. |
| RCC-031a | `spawnunit` land placement | first placement and subsequent clicks | tactical land | terrain cursor | Both paths place the company directly. Each body searches for free space, the point first, then rings out to 2500 (PL-03 in [space movement](space-movement.md)). A spot is free when the cell under the centre is Clear (no mover is passed, so no movement class widens it and the room around the centre does not count) and the body's model box, unscaled and unturned, meets no world box of a collidable object; land obstacles count through their cells only (PL-05). Rings are 1.2 times the larger side of that unscaled box apart. Neither an allied enabling point (LC-44) nor a hostile prevention radius (LC-45) enters this search. Those zones govern paid reinforcement drops. | debug build, command, repeat click, company creation, body placement and free-space search read 2026-12-20 | Ours: the same search, cell test and boxes. It needs no sight of the point. Differences: each member of a company starts from its own formation slot, where the original starts every member from the point; only mobile bodies block with a box; the box test ignores height, where the original on land compares the boxes in height too (only in space does it widen the searched box up and down), so ours can move a spawn aside for a flyer well above the point; a spot on a pad that holds a console structure refuses the order; population room is still required; with no free spot in reach ours refuses, where the original uses the world origin. |
| RCC-031b | `spawnunit` in space, a variant whose base no layer defines | unit type name | tactical space | terrain cursor | The type exists with its own tags only. With a present model of its own it is created at the point and drawn, with every damage effect of the model showing at once. It takes damage against its own `Tactical_Health`, starts without shields although it authors them, and accepts a move order without moving. When its health is gone it stays in place and becomes neutral. | debug build, one such type on the Remake chain, two battles, scripted orders and damage, 2026-12-23 | partial: ours spawns it without its own tags and undrawn, and the console says that its base type is missing. Our catalogue refuses a variant without its base, and drawing one needs a rule for every reader of the catalogue. |
| RCC-032 | `bombard` | optional argument | land battle | a planetary bombard manager | Toggles planetary bombard mode, passing the argument to it. | debug build | missing |
| RCC-033 | `TestEnemyConvert` | none | tactical | selected unit | Creates a fixed corruption-blast projectile at the highest-ranking selected unit, owned by the local player's primary enemy, facing the way the unit faces. | debug build | missing |

### Render types

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-034 | `RenderFrustum` | none | any scene | none | Toggles view-frustum culling debug drawing and prints the state. | debug build | never (engine-specific) |
| RCC-035 | `RenderShadows` | none | any scene | none | Toggles shadow rendering and prints the state. | debug build | missing |
| RCC-036 | `RenderShaderLOD` | FF, FIXEDFUNCTION, DX8, DX8ATI, DX9 (and others) | any | none | Sets the shader detail level by name and prints it. | debug build | never (graphics-driver specific) |
| RCC-037 | `RenderWaterLOD` | 0, 1 or 2 | any | none | Sets the water detail level; any other value prints an example of the usage. | debug build | never (graphics-driver specific) |
| RCC-038 | `RenderParticles` | none | any scene | none | Toggles particle rendering and prints the state. | debug build | missing |
| RCC-039 | `RenderDebugFrame` | optional count (default 1) | any | none | Arms the renderer's call logger. A non-empty argument is read as a number and passed to the logger; with none, the value passed is 1. Prints nothing. | debug build | never (graphics-driver specific) |
| RCC-040 | `RenderTerrain` | none | any | none | Toggles terrain rendering and prints the state. | debug build | missing |
| RCC-041 | `RenderFOW` | none | any | none | Flips the active mode's FOW rule and the graphics driver's FOW drawing to the same new value in one step, then prints the resulting on/off state. No arguments. | debug build | missing (`reveal` shows everything but does not turn the rule off) |
| RCC-042 | `RenderRocketPath` | none | tactical | none | Toggles drawing the flight path of rockets and prints that it toggled. | debug build | missing |
| RCC-043 | `RenderWater` | none | any | none | Toggles water rendering and prints the state. | debug build | missing |
| RCC-044 | `RenderStateSort` | none | any | none | Flips the graphics driver's render-state sort switch and echoes the new on/off value. No arguments; nothing else is touched. | debug build | never (graphics-driver specific) |
| RCC-045 | `RenderObjects` | none | any scene | none | Toggles rendering of objects and prints the state. | debug build | missing |
| RCC-046 | `RenderHeatDebug` | none | any | none | Flips the graphics driver's heat-distortion debug view and prints the new state as 0 or 1. No arguments. | debug build | never (engine-specific) |
| RCC-047 | `RenderOcc` | none | any | none | Flips the occlusion-shader manager's silhouette pass between drawn and not drawn, then echoes the resulting state. No arguments. | debug build | never (engine-specific) |
| RCC-048 | `RenderFrameEffectCommand` | none | any | none | Runs a random frame-effect test (a screen wipe in one of six fixed directions). | debug build | never (test effect) |
| RCC-049 | `RenderDumpThinkList` | none | any scene | none | Records the current scene’s update list in the debug log when a scene exists. | debug build | never (engine-specific) |

### Passability

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-050 | `resetpass` | none | land battle | none | Recomputes the land passability information. Ignored outside land battles. | debug build | missing |
| RCC-051 | `showpass` | none | land battle | none | Switches the land debug view to the passability map. | debug build | missing |
| RCC-052 | `showrect` | none | land battle | none | Switches the land debug view to the passability rectangles. | debug build | missing |
| RCC-053 | `showrawzone` | none | land battle | none | Switches the land debug view to the raw zones. | debug build | missing |
| RCC-054 | `showzone` | none | land battle | none | Switches the land debug view to the zones. | debug build | missing |
| RCC-055 | `showaizone` | none | land battle | none | Toggles drawing of the AI hint zones. | debug build | missing |

### Camera and rendering

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-056 | `Scroll` | none | any | none | Flips the gameplay UI's edge-of-screen camera scrolling and echoes the new on/off state. No arguments. | debug build | missing (Options setting) |
| RCC-057 | `RenderSoftShadows` | none | any | none | Toggles soft shadows and prints the state (the message says shadow rendering). | debug build | never (graphics-driver specific) |
| RCC-058 | `peer` | any other command line | multiplayer | a running game | Wraps the rest of the line in a synchronized debug event so every peer runs that command at the same moment. Without it most commands act on this machine only. | debug build | missing (our cheat commands are synchronized orders, but no peer prefix verb exists) |
| RCC-059 | `markers` | none | any | none | Flips the object manager's marker visibility: shown markers are hidden, hidden ones are shown. No arguments and no output. | debug build | missing |
| RCC-060 | `SetTextureMip` | mip level number | any | none | Reads the argument as a number, applies it as the graphics driver's texture mip level, then forces a texture reload. Without an argument it does nothing. | debug build | never (graphics-driver specific) |
| RCC-061 | `coltest` | none | space | none | Creates three fighters at fixed positions and runs a collision test between them. | debug build | never (fixed test scene) |
| RCC-062 | `fast` | none | any | none | Flips one global fast-mode flag. No arguments and no output; the handler only sets the flag, and what reads it was not followed. | debug build | missing |
| RCC-063 | `showoccbox` | optional layer name | tactical | an object-tracking system | Shows the object-tracking occupation boxes of the named space layer. | debug build | missing |
| RCC-064 | `FighterLines` | none | space | none | Switches the fighter destination-line overlay on or off. | debug build | missing |
| RCC-065 | `playablebounds` | none | tactical (space or land) | a tactical camera | Toggles drawing of the map's playable boundary. | debug build | missing |
| RCC-066 | `DynamicLOD` | none | any | none | Toggles dynamic mesh detail and prints the new state. | debug build | never (engine-specific) |
| RCC-067 | `lod` | 0.0 to 1.0 | any | none | Sets the global mesh detail level; outside the range it prints the usage line. | debug build | never (engine-specific) |

### Pathing and diagnostics

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-068 | `ObjectStats` | none | any | none | Writes object-manager statistics (the main and the unsynchronized manager) to the debug log. | debug build | never (engine memory dump) |
| RCC-069 | `Objdiag` | none | any | none | Enables or disables object diagnostics and synchronizes the associated overlay with that setting. | debug build | missing |
| RCC-070 | `Celldiag` | none | tactical | none | Toggles per-cell information in that overlay. | debug build | missing |
| RCC-071 | `wire` | none | land battle | none | Toggles wireframe drawing of the terrain (in a fixed colour). | debug build | missing |
| RCC-072 | `SpaceFindPath` | none | space | a selected ship | Runs a space path search for the first selected ship between two fixed points with threat considered. | debug build | never (fixed test points) |
| RCC-073 | `DisplayLandPaths` | on/true/yes or other = off | land | none | Shows or hides the paths found by the land path finder (its help text wrongly says it tests space paths). | debug build | missing |
| RCC-074 | `DisplaySpacePath` | on/true/yes or other = off | space | none | Shows or hides the predicted movement paths of space units. | debug build | missing |
| RCC-075 | `ForceTrivialPath` | on/true/yes or other = off | land | none | Selects straight-line static terrain routing when given true, on or yes; other input restores normal routing. | debug build | missing |
| RCC-076 | `RefindPathCommand` | none | land | none | Requests another search using the dynamic land path finder’s previous query. | debug build | missing |
| RCC-077 | `RefindSpacePath` | none | space | none | Requests another search using the space path finder’s previous query. | debug build | missing |
| RCC-078 | `DisplayApprox` | on/true/yes or other = off | space | none | Switches the collision system's drawing of its approximation shapes on or off. The words true, on or yes (any case) mean on; any other text, or no argument, means off. Silent. | debug build | missing |
| RCC-079 | `DisplayFormationBounds` | on/true/yes or other = off | tactical | none | Controls the formation system's debug drawing of its bounding lines. The words true, on or yes (any case) switch it on; any other text, or no argument, switches it off. Silent. | debug build | missing |
| RCC-080 | `DisplayLandGraph` | on/true/yes or other = off | land | none | Sets whether the dynamic land path-finder draws its navigation graph. The words true, on or yes (any case) mean draw; any other text, or no argument, means stop drawing. Silent. | debug build | missing |
| RCC-081 | `TestLandGraph` | none | land | a selected unit | Takes the first unit in the local player's selection and has the dynamic land path-finder run its graph self-test from that unit's own position to the same position. Does nothing with an empty selection. No arguments. | debug build | missing |
| RCC-082 | `ObjectPreview` | none | any | none | Toggles the profile setting that disables cinematic previews of objects and writes the profile file (the change persists). | debug build | missing |
| RCC-083 | `DisplayObjectLandGraph` | object id | land | a valid object id | Looks the object up by id, takes the path it is currently following (the top path tracker of its locomotor) and flips the debug drawing of that path's graph. An unknown id, a missing locomotor or no active path does nothing, silently. | debug build | missing |
| RCC-084 | `DisplayObjectPath` | object id | tactical | a valid object id | Same lookup as DisplayObjectLandGraph (object id, then its active movement path), but flips the drawing of the path line itself instead of its graph. Silent when the id is unknown or there is no path. | debug build | missing |

### AI and Lua

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-085 | `SwitchControl` | faction name, then an AI player type name or `Human` | any | none | Changes who controls a faction: `Human` removes its AI; an AI type name replaces its AI with a new one of that type (same type does nothing). | debug build | missing |
| RCC-086 | `SuspendAI` | none | any | none | Toggles all AI processing on or off (all game modes) and logs and clicks. | debug build | missing |
| RCC-087 | `DumpLuaScriptPoolCounts` | none | any | none | Asks the Lua script class to write its script-pool counters to the debug log; nothing appears on screen. No arguments. | debug build | never (retail script pool) |
| RCC-088 | `UseLocalDataPaths` | none | any | none | Stops using the user documents folder for save data (switches saves to local paths). | debug build | never (our launcher owns paths) |
| RCC-089 | `SetGoalBudget` | whole number 1-5 | any | none | Sets the AI goal budget; 0 and numbers above 5 are ignored. | debug build | missing |
| RCC-090 | `attach` | script name | any | none | Attaches the console to a Lua script: an existing active script of that name, else a script of the story mode, else it loads a new one; detaches any previous attachment. Prints a message if none can be found or loaded. | debug build | missing |
| RCC-091 | `lua` | Lua text | any | an attached script | Runs the text in the attached script's Lua state and prints the result, or the error; with no script attached it prints how to attach. | debug build | missing |
| RCC-092 | `exec` | file name | any | a text file | Reads a text file of console commands and runs each line (blank lines and lines starting with a dash are skipped); prints an error if the file cannot be opened. | debug build | missing |
| RCC-093 | `luadebug` | none | any | none | Starts the game's Lua debug server (a network debugger endpoint). | debug build | never (retail-specific server) |
| RCC-094 | `AILogStyle` | Heavy, Normal or None | any | none | Sets how much the AI writes to its log; anything else means None. | debug build | missing |
| RCC-095 | `AIFF` | facility name, or `clear` | any | none | Adds an AI log facility to the filter (making the log Heavy if it was off; the first add also keeps the ERROR and WARNING facilities); `clear` empties the filter so everything logs. | debug build | missing |
| RCC-096 | `viewall` | none | any | none | Toggles the local player's view between normal and seeing everything (fog rules ignored), for AI debugging. | debug build | missing (the separate AI-debug view is not implemented) |
| RCC-097 | `DisplayPerception` | faction name, dotted perception query (none = hide) | galactic | an AI-controlled faction | Shows the values of a perception query (a dot-separated chain of perception terms) for that AI player's view of each planet on the galaxy map; a wrong faction, a human faction or an unknown term hides it. | debug build | missing |
| RCC-098 | `AID` | none or a number | any with an active game | none | With no number toggles the AI diagnostics view: a numbered text menu drawn on the debug layer and refreshed every frame, listing the AI's systems and details. A number descends into that child page. Turns itself off when no game is active. | debug build | missing |

### GC

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-099 | `Build` | none | land battle | selected builders | Asks each selected unit that can build on the battlefield (for example a base build pad) to make its debug test build object. | debug build | missing |
| RCC-100 | `TechLevel` | whole number | any | none | Sets the local player's tech level to the number (every controllable player in multiplayer); with no number it does nothing; plays the click. | debug build | partial (`TechLevel` maps to galactic `tech`; no-number and multi-player semantics differ; ours clamps to the player's maximum, WGEP-42) |
| RCC-101 | `complete` | player id | galaxy map or tactical | a player id | Galaxy map: forces the first item of both production queues of every planet that player owns to finish. Tactical: finishes that player's tactical build queue and makes every recharging ability of the selected units ready on the next frame. | debug build | partial (`complete` covers galaxy production. In space battles and single-player land skirmishes, `complete [player]` makes the first paid build in each queue and all that player's pad structures under construction due this tick. Normal production checks still apply. Ability cooldowns stay unchanged; the project's own standing switches `recharge` and `instantbuild` cover them and repeat the build effect every tick for the typist's side, `instantbuild` on the galaxy map too.) |
| RCC-102 | `PCV` | optional whole number | galactic | a selected planet | With no number logs the selected planet's current credit value; with a number of zero or more it overrides that planet's base credit value and flags its owner's income as changed. | debug build | missing |
| RCC-103 | `RebelLandBase` | level 0-5 | galactic | a selected planet | Sets the selected planet's ground base level for the Rebel faction (0 removes it); other values are refused. | debug build | missing |
| RCC-104 | `RebelStarBase` | level 0-5 | galactic | a selected planet | Creates and places the Rebel starbase of that level (1-5) on the selected planet; 0 clears its space structures and sets the level to 0. | debug build | missing |
| RCC-105 | `EmpireLandBase` | level 0-5 | galactic | a selected planet | The same as RebelLandBase for the Empire faction. | debug build | missing |
| RCC-106 | `EmpireStarBase` | level 0-5 | galactic | a selected planet | The same as RebelStarBase for the Empire faction. | debug build | missing |
| RCC-107 | `TestGalacticFindPath` | two planet type names | galactic | none | Finds a path between the two planets for the local player treating neutral, hostile and defended planets all as passable; result only goes to the log. | debug build | missing |
| RCC-108 | `BlackMarketAbilities` | none | galactic | none | Flips the global flag that ties ability availability to the black market, and plays the GUI dialog button-press sound as feedback. No arguments and no printed text. | debug build | missing |
| RCC-109 | `StoryLogging` | none | any | none | Toggles the story system's debug log output. | debug build | missing |
| RCC-110 | `RevealPlanet` | planet type name | galactic | none | Toggles the local reveal of every planet of that type (a revealed planet is shown regardless of fog); refreshes its visibility. | debug build | partial (`reveal` is the whole galaxy only) |
| RCC-111 | `RevealAll` | none | galactic | none | Marks every planet as revealed for the local player and refreshes visibility (one way, no toggle). | debug build | partial (`RevealAll` turns on local galactic display reveal, not persistent discovery) |
| RCC-112 | `RandomStory` | none | galactic | none | Runs the random-story mode's generator once. No arguments and no output. | debug build | missing |
| RCC-113 | `setvar` | flag name, whole number | any | none | Sets the named story flag to the number. | debug build | missing |
| RCC-114 | `TriggerEvent` | event name | any | an active story | Triggers a story event by name in the active mode's story. | debug build | missing |
| RCC-115 | `activateplot` | plot name | any | an active story | Turns a sub-plot of the active mode's story on. | debug build | missing |
| RCC-116 | `deactivateplot` | plot name | any | an active story | Turns a sub-plot of the active mode's story off. | debug build | missing |
| RCC-117 | `Victory` | faction name | any mode with a victory monitor | a faction name | Destroys every unit of every enemy of that faction, clears pending victory waits and any playing movie, marks that faction's victory conditions as occurred and adds a story-triggered victory for it, so the game ends in its victory. | debug build | partial (`victory <faction>` covers galaxy victory and, in space battles, `victory` removes every hostile object and decides the battle at once; land battles and playing movies remain) |
| RCC-118 | `dumpstory` | none | any | an active story | Writes the story status to the debug log. | debug build | missing |
| RCC-119 | `forceskirmishrules` | none or `false` | galactic | none | Turns on the game-mode manager's rule override, so battles launched from the campaign play under skirmish rules. Only the literal argument false (any case) turns it back off; any other text, or none, leaves it on. Silent. | debug build | missing |
| RCC-120 | `fastcorrupt` | none | galactic | none | Toggles fast corruption: tactical missions of the corruption mechanic are skipped; prints the new state. | debug build | missing |
| RCC-121 | `AllCampaigns` | none | menu/galactic | none | Changes whether campaign selection includes all campaigns; also switches teleport mode. | debug build | missing |
| RCC-122 | `TestVictory` | none | any mode with a victory monitor | none | Makes the active mode test its victory conditions for the local player now. | debug build | missing |

### Multiplayer

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-123 | `slobby` | none | menu | a Steam session | Brings up the Steam lobby dialog by activating that singleton dialog. No arguments; only meaningful when the Steam layer is present. | debug build | never (platform specific) |
| RCC-124 | `sover` | optional page name | any | a Steam session | Opens the Steam overlay (on the named page when one is given). | debug build | never (platform specific) |
| RCC-125 | `Netdiag` | none | multiplayer | none | Reads the network-diagnostics state and sets the opposite one. No arguments and no printed output; the handler does not check the mode itself. | debug build | missing |
| RCC-126 | `Profile` | none | any | none | Switches the profiler diagnostic view between enabled and disabled. | debug build | never (retail profiler) |
| RCC-127 | `ProfSlow` | optional fraction | any | none | Toggles logging of slow frames; the fraction argument is read when turning it off. | debug build | never (retail profiler) |
| RCC-128 | `ProfDump` | csv or xml | any | none | Writes the profiler's collected figures to a new file named _ProfileData_ plus a per-call counter, as CSV by default or as XML when the argument starts with xml (any case); then prints the name of the file written. | debug build | never (retail profiler) |
| RCC-129 | `TestIM` | none | any | none | Registered, but the handler is empty. | debug build | never (no effect in retail) |
| RCC-130 | `TestBS` | none | any | none | Registered, but the handler is empty. | debug build | never (no effect in retail) |
| RCC-131 | `TestBL` | none | any | none | Registered, but the handler is empty. | debug build | never (no effect in retail) |
| RCC-132 | `lockstep` | none | multiplayer | none | Switches the frame synchronizer into sync-check (lockstep) mode. | debug build | never (ours has its own lockstep) |
| RCC-133 | `deepsync` | none | multiplayer | none | Toggles extended state logging for sync checks. | debug build | never |
| RCC-134 | `forceoos` | none | multiplayer | none | Requests an out-of-sync condition from the frame synchronizer. | debug build | missing |
| RCC-135 | `randomsync` | none | multiplayer | none | Toggles the random-number sync check dump. | debug build | never |
| RCC-136 | `synclogfilter` | facility number | multiplayer | none | Turns the random sync check on and sets which log facility it records. | debug build | never |
| RCC-137 | `ModemSim` | sub-command and values (none = help) | multiplayer | none | Controls a simulated modem link (network speed and loss) with its own sub-commands; prints help with no arguments. | debug build | never (retail network simulator) |

### Frames

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-138 | `nextevent` | none | replay playback | a playback | Tells the frame synchronizer to advance replay playback to the following recorded event; run cancels that. No arguments and no output. | debug build | missing |
| RCC-139 | `run` | none | replay playback | a playback | Tells the frame synchronizer to drop its step-to-next-recorded-event request, so replay playback carries on at normal pace. No arguments and no output. | debug build | missing |
| RCC-140 | `deleteevent` | none | replay playback | a playback | Drops the next not-yet-played event from the scheduled-event queue during replay playback. No arguments and no output. | debug build | missing |
| RCC-141 | `step` | none | any | none | Flips the frame synchronizer's single-step switch and echoes the new on/off state. No arguments; what advances a frame while it is on is outside this handler. | debug build | missing |
| RCC-142 | `spew` | none | any | none | Flips one global debug switch for logging synchronized-event traffic. No arguments and no output. | debug build | never |

### SFX

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-143 | `WeatherAudio` | optional type, intensity 0.0-1.0 | any | none | With no arguments stops the weather audio; with a type and intensity starts that weather sound; prints the usage line. | debug build | missing |
| RCC-144 | `AudioTest` | none | any | none | Registered, but the handler is empty. | debug build | never (no effect in retail) |
| RCC-145 | `AudioStats` | none | any | none | Writes statistics of the audio, SFX, music, speech and weather systems to the debug log. | debug build | never |
| RCC-146 | `AudioPause` | none | any | none | Pauses seven audio subsystems in turn (master audio, effects, music, speech, speech conversations, effect conversations, weather) and writes one line to the debug log. No arguments. | debug build | missing |
| RCC-147 | `AudioResume` | none | any | none | Resumes the same seven audio subsystems that AudioPause stops (master, effects, music, speech, speech conversations, effect conversations, weather) and writes one debug-log line. No arguments. | debug build | missing |
| RCC-148 | `Taunt` | none | multiplayer/skirmish | a taunt list | Broadcasts a random player taunt of the local faction. | debug build | missing |

### Misc

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-149 | `genmappreview` | none | any | a loaded map | Starts the engine's preview-picture generator for the currently loaded map. No arguments and no on-screen output. | debug build | never (editor tool) |
| RCC-150 | `ho` | none | land battle | none | Hides or shows every game object in the land scene. | debug build | missing |
| RCC-151 | `hg` | none | any | none | Shows or hides the command bar’s grab handle. | debug build | missing |
| RCC-152 | `RefCountTracking` | none | any | none | Sets a global flag that switches reference-count tracking on and has no off counterpart among the commands. No arguments and no output. | debug build | never (retail internals) |
| RCC-153 | `LeakCheck` | none | any | none | Enables or disables the check for leaks performed each frame. | debug build | never (retail internals) |
| RCC-154 | `mempool` | none | any | none | Writes memory pool statistics to the debug log. | debug build | never (retail internals) |
| RCC-155 | `RenderBackBuffer` | width, height (none = default) | any | none | Resizes the back buffer; with no arguments it resets it. | debug build | never (graphics-driver specific) |
| RCC-156 | `RenderStats` | none | any | none | Shows or hides the renderer’s statistics view and reports the change. | debug build | never (engine-specific) |
| RCC-157 | `RenderVerboseStats` | none | any | none | Flips an on/off flag kept inside the command object itself and prints Toggled with the new state; when the flag turns off, the handler also frees that object, so a second call is unsafe in the debug build (read only, not run live). | debug build | never (engine-specific) |
| RCC-158 | `testvfptr` | none | any | a selected object | Overwrites and restores part of the first selected object to test the virtual-table validity check. | debug build | never (retail internals) |

### Crash command

| Rule | Command | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-159 | `crash` | none | any | none | Writes to an invalid memory address on purpose, so the game crashes. | debug build | never |

## Summary

- In the debug build: all 159 listed names exist; none of the list is missing from it.
- Status in ours across the 159 rows: have 2, partial 11, missing 96, never 50.
- Five registered commands do nothing in the debug build (`space`, `TestIM`, `TestBS`, `TestBL`, `AudioTest`): their handlers are empty.
- `AllCampaigns` also toggles the instant-move mode in the same call; `DisplayLandPaths` describes itself as a space path test but shows land paths. Both read as retail slips, recorded as found.

## Unknowns

- Static read only: no command was run live. The prefix-collision rule (RCC-M03) and the meaning of the number given to `endgame` (read as the winning side) are inferred from the handlers.
- "Works in" is taken from each handler's own mode checks; a command with no check may still misbehave in a mode its author never tried.
- Several effects are one global switch whose consumers were not traced (`CeaseFire`, `ObjectsDamaged`, `DeadEye`, `FightersPreserveZ`); only the switch is a claim, not every place it is read.
- Cheat marking, replay recording and multiplayer sync are our own design for the commands we add; the original has none of it (RCC-M07).

## Debug keys

| Rule | Key | Arguments | Works in | Needs | Observable behaviour | Source | Ours |
|---|---|---|---|---|---|---|---|
| RCC-K01 | `F` | none | single-player game modes; main menu has a separate display effect | debug keys enabled; no active dialog; key not consumed earlier | Cycles the local player through factions marked eligible for debug switching, refreshes visibility in every loaded mode and plays a click. Outside replay, if the destination has no AI, it marks that player human and clears the others' human flags. The switch does not itself transfer AI control: an AI-controlled destination retains its AI, and the old faction is not automatically given one. Selection, HUD, queued work, story, scoring, victory, music, advisor and saves were not established by this static read. In the main menu the key instead toggles a screen frame; multiplayer does not perform the switch. See RCC-015 for the playback-oriented command and RCC-085 for the separate controller command. | debug build | missing |
