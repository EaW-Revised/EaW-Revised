# Console guide

Open the console with the key below Esc and left of `1`. Press it again or press Esc to close it.
You can change the **Console key** in **Options > Controls**. The game keeps running while you type.

Try `help` to see what works here, `help spawn` to check the arguments or `list types` to find a unit.
Press Tab to complete a word, Shift+Tab to cycle backwards and Enter to run the command.
Up and Down recall earlier commands. PageUp and PageDown scroll the output. Ctrl+L clears it.

## Where commands work

| Where you are | Commands available |
|---|---|
| Menus | General commands. Only `list commands` has entries. The performance overlay needs a game. |
| Campaign map | General and [galactic commands](#galactic). |
| Space skirmish or campaign space battle | General and [battle commands](#space-battle) except `navmesh`. Only the host can use `movement` in multiplayer. |
| Single-player land skirmish | General commands and the [land skirmish commands](#land-battle). |
| Campaign land battle | General commands, `speed` and `selected`. Multiplayer also allows `reveal` for your own screen. |

Single-player games allow cheats from the start. In multiplayer the host must tick **Advanced > Allow cheats**
in the game room before starting. The default is off. Without permission, every command is refused and the
console stays closed in battle. The setting is fixed for the game and carries over when you load a save.
Replays and watched battles accept no game orders.

### The CHEATS marker

In single player, the first cheat the game applies adds **CHEATS** to the map or battle, the Load list and
the results. The mark stays in the save. In multiplayer, enabling cheats marks the game from the start
(since 0.3.16). Everyone sees **Cheats allowed** until a player uses a cheat, then **CHEATS**.

Cheats travel as game orders and are recorded for saves and replays. Information commands, local overlays
and `speed` leave the cheat mark unchanged. Galactic `speed` uses the clock bar's normal order.
Galactic `reveal` affects only your display. Battle `reveal` is a recorded cheat in single player.
In multiplayer it changes only your own screen and sends no order.

## Naming things

Use the full command name or an alias. Case does not matter. Put names containing spaces in double quotes.
Angle brackets mark required arguments and square brackets mark optional ones. Leave the brackets out when typing.

| Argument | What to type |
|---|---|
| Player or faction | `me`, a slot such as `p2` or `2`, or a unique faction name. Use the slot if two players share a faction. |
| Planet | A planet name or `here` for the selected planet. |
| Type | A type from the loaded game or mod. Use Tab or `list types` to find its ID. |
| Unit or fleet | A visible object's ID or `sel` for your selection. Use `selected` to check IDs. |
| Switch | `on` or `off`. Boolean arguments also accept `true` or `false` and `1` or `0`. |

For example, `money 5000 p2` credits player 2, whether human or AI, teammate or opponent.
Check the result with `balance p2`. Use `money -5000 p2` to take up to 5,000 credits back.
Battle orders require a playing slot. Use `list factions` to check the names and slots.

## Commands that work everywhere

`list` accepts `commands`, `factions`, `planets`, `types`, `fleets`, `units` and `events`.
Which lists have entries depends on the current game. Add a search term to filter the results.

<!-- BEGIN GENERATED: core -->

| Command | Aliases | Arguments | What it does | Example | Replays and saves | Limits |
|---|---|---|---|---|---|---|
| `help [command]` | `?` | `command`: A command to explain. | Lists the commands you can use here, or explains one. | `help money` | Local command: nothing is sent to the game, so nothing is recorded or saved. | none |
| `list <kind> [prefix]` | `ls` | `kind`: What to list (for example `units` or `planets`).<br>`prefix`: Only names containing this text. | Lists the names the current game offers for an argument kind. | `list planets cor` | Local command: nothing is sent to the game, so nothing is recorded or saved. | none |
| `clear` | `cls` | none | Empties the console output. | `clear` | Local command: nothing is sent to the game, so nothing is recorded or saved. | none |
| `history [n]` | none | `n`: How many entries. Default: `20`. | Shows your last commands. Consecutive identical lines appear once (since 0.3.16). | `history 5` | Local command: nothing is sent to the game, so nothing is recorded or saved. | none |
| `fps [enabled]` | `perf` | `enabled`: `on` or `off`. | Switches the performance overlay (the F3 overlay) on or off. With no argument it toggles. | `fps on` | Local command: nothing is sent to the game, so nothing is recorded or saved. | Skirmish and campaign only; the menus have no overlay. |
| `version` | `ver` | none | Shows the game version and loaded content. | `version` | Local command: nothing is sent to the game, so nothing is recorded or saved. | none |
| `cheats` | none | none | Says whether cheats are permitted in this game and whether any have been used. | `cheats` | Local command: nothing is sent to the game, so nothing is recorded or saved. | Reports "no active game" on a menu. |

<!-- END GENERATED: core -->

## Galactic

These commands work on the galaxy map of a campaign. Objects and names are limited to what you can see.

<!-- BEGIN GENERATED: galactic -->

| Command | Aliases | Arguments | What it does | Example | Replays and saves | Limits |
|---|---|---|---|---|---|---|
| `money <amount> [faction]` | `cash`, `$` | `amount`: Whole credits; negative removes credits.<br>`faction`: Player: `me`, `p<N>`, the slot number or the faction's own name. Any slot works, teammate or enemy, human or AI. Default: `me`. | Adds credits to a faction. | `money 5000 p2` | Journaled as a cheat command; replays and saves of the game repeat it exactly. | At most 1,000,000,000 credits either way per command; zero is refused. |
| `spawn <type> [count] [faction] [planet]` | `su` | `type`: A unit or fleet type the campaign can create.<br>`count`: How many, 1 to 50. Default: `1`.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`.<br>`planet`: A planet name, or `here` for the selected planet. Default: `here`. | Creates objects in orbit. Enemy forces there can trigger a battle. | `spawn <type> 2 p2 here` | One journaled entry per object; replays and saves repeat it exactly. | At most 50 per command. Only types the campaign knows how to create are offered. |
| `kill [target]` | `destroy` | `target`: A fleet or object id you can see, or `sel` for the selection. Default: `sel`. | Removes fleets or objects at once, without a battle. | `kill sel` | Journaled as a cheat command; replays and saves repeat it exactly. | At most 50 per command. Only objects you can currently see are offered. |
| `owner <planet> [faction]` | `conquer` | `planet`: A planet name or `here`.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`. | Gives a planet to a faction. | `owner here me` | Journaled as a cheat command; replays and saves repeat it exactly. | On planets with political control, the new owner gains full control. The previous owner's starbase, special structures, ground units and orbiting fleets leave. Otherwise only ownership changes. |
| `tech [level] [faction]` | `techup`, `TechLevel` | `level`: The tech level to set.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`. | Sets a faction's tech level, at most its own maximum in this campaign. With no level it adds one. | `tech 3` | Journaled as a cheat command; replays and saves repeat it exactly. | A negative level, or one past the highest level the game supports, is refused. |
| `speed <factor>` | `sp` | `factor`: Galactic speed factor above zero. | Sets the galactic game speed through the same order the clock bar sends. | `speed 2` | Recorded like any speed change from the clock bar; it is not a cheat and does not mark the game. | With multiple human players the maximum factor is 2. |
| `balance [faction]` | `credits`, `bal` | `faction`: A player to list: `me`, `p<N>`, the slot number or the faction's own name. Default: every player. | Lists every player's credits: slot, name and human or AI. | `balance` | Local command: nothing is sent to the game, so nothing is recorded or saved. | Only where cheats are permitted, because it shows the other players' money. |
| `selected` | none | none | Shows the selected fleet: id, faction, planet and number of units. | `selected` | Local command: nothing is sent to the game, so nothing is recorded or saved. | The selected fleet only. A fleet on the move shows no planet, and a count you do not know is left out. |
| `reveal [shown]` | `fow`, `RevealAll` | `shown`: `on` or `off`. | Shows the whole galaxy on your screen. With no argument it toggles. `RevealAll` always turns it on. | `reveal on` | Draw-only and local to your screen: the game, saves and replays never see it. | In multiplayer it needs the host's Allow cheats and changes only your screen. |
| `complete <player>` | none | `player`: Player or faction name. | Makes each owned planet queue front due for normal production. | `complete p1` | Journaled as a cheat command; replays and saves repeat it. | Normal production limits apply. |
| `instantbuild [shown]` | none | `shown`: `on` (also `true`, `1`) or `off` (also `false`, `0`). With no word the game flips the switch itself, in command order; the echo says `toggled`. | Everything you build or research on your planets finishes at once for as long as it is on. | `instantbuild on` | Journaled as a cheat command; replays and saves repeat it. A save made while it is on keeps it on. | Your own faction only; an AI gains nothing. One entry per queue finishes each tick. Prices, limits, prerequisites and room for ground units still apply. Battles have their own switch. |
| `victory <faction>` | none | `faction`: Player or faction name. | Forces victory after removing enemy units. | `victory p1` | Journaled as a cheat command; replays and saves repeat it. | Refused if a winner is pending; does not stop a playing movie. |
| `debug_ids [shown]` | none | `shown`: `on` or `off`. | Shows the id of a hovered planet or fleet. Off until switched on; with no argument it toggles. | `debug_ids on` | Draw-only and local to your screen: the game, saves and replays never see it. The switch itself is not saved. | Only where cheats are permitted. The galaxy map and a battle each have their own switch. |

<!-- END GENERATED: galactic -->

Use `list fleets` to find visible fleets or `selected` (since 0.3.16) to inspect the selected fleet.
With `debug_ids on`, hover over a planet, fleet or battle object and press Ctrl+Shift+C to copy its ID.

To finish the first build in each queue on your planets once, use `complete me`. For ongoing production,
use `instantbuild on` (since 0.3.16). The galaxy and each battle have separate switches.

## Space battle

Space skirmishes and campaign space battles share these commands. The table also includes the land-only
`navmesh` command for reference. See [Land battle](#land-battle) for the subset available there.

For `spawn`, type the unit's ID or a unique prefix of its display name. If several types match, use Tab
to choose one. To repair the entire selection, type `heal`. To destroy it, type `kill`.

Available since 0.3.16, `heal` even restores destroyed hardpoints. This deliberately differs from the original
game, where destroyed hardpoints stayed destroyed. Other additions since 0.3.16 include `recharge`,
`instantbuild`, `collision` and [movement settings](#movement-settings).

<!-- BEGIN GENERATED: battle -->

| Command | Aliases | Arguments | What it does | Example | Replays and saves | Limits |
|---|---|---|---|---|---|---|
| `money <amount> [faction]` | `cash`, `$` | `amount`: Whole credits, 1 to 1,000,000,000; negative takes credits away.<br>`faction`: Player: `me`, `p<N>`, the slot number or the faction's own name. Any slot works, teammate or enemy, human or AI. Default: `me`. | Adds credits to any player's ledger for the rest of the battle; a negative amount takes them away. | `money 5000 p2` | Journaled as a cheat command under your own key, naming the player; replays repeat it exactly. | At most 1,000,000,000 credits either way per command; zero is refused and a balance stops at zero. A slot that takes no orders is refused. Includes single-player land skirmishes. |
| `spawn <type> [count] [faction] [at]` | `su` | `type`: A unit type the battle can create.<br>`count`: One on land, 1 to 50 in space. Default: `1`.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`.<br>`at`: Where: two numbers `x y`, `cursor` or `camera`. Default: `cursor`. | Places one eligible company or fixed-pad structure in a single-player land skirmish. In space, places units on a centred grid 250 world units apart. | `spawn <type> 4 p2 cursor` | Journaled as a cheat command; replays repeat it exactly. | In space, up to 50 units of any faction for any faction. On land, use Tab to find eligible types. Companies need population room and free, passable ground for every member. Structures need a clear build pad. Wait for pending landings to finish. No pool entry is spent. Console-created units cannot enter garrisons. |
| `kill [target] [-silent]` | `destroy` | `target`: A unit id (the suggestions read `id Name (Faction)`; `selected` lists the selected ones), or `sel` for every selected unit. Default: `sel`.<br>`-silent`: Remove the unit with no death. | Destroys a unit so that it dies as in combat; `-silent` removes it with no death. | `kill sel -silent` | Journaled as a cheat command; replays repeat it exactly. | Space battles and single-player land skirmishes. Only units you can see. On land a squad is one target and all its bodies die; the squad inside a building fares as when combat destroys the building. `-silent` is for space battles only. The echo names each unit it took. |
| `movement [part] [value]` | none | `part`: A rule name or `reset`. Use `sides` for the share of parking room across a ship, from 0.5 to 1. The default is two thirds and 1 restores circles.<br>`value`: Use Tab for choices. Numeric rules take decimal values. | Lists space movement rules, marks changed values with * and edits one rule at a time. | `movement routebox always` | Changes and resets are journaled. Listing sends nothing. | Space only. Cheats must be allowed. Only the host in multiplayer. |
| `heal [target]` | none | `target`: `sel` (the current selection) or the numeric id of a unit you can see. Default: `sel`. | Fully restores hull, shields and all hardpoints of the selected units or a unit named by ID. | `heal sel` | Journaled as a cheat command; replays repeat it exactly. | Any unit you can see, whoever owns it. A squad or squadron is healed as a whole. Restoring destroyed hardpoints is a deliberate difference from the original game. Each restored hardpoint works again and reappears on the model. Space battles and single-player land skirmishes. |
| `reveal [faction] [shown]` | `fow`, `RevealAll` | `faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`.<br>`shown`: `on` (also `true`, `1`) reveals; `off` (also `false`, `0`) puts the faction's own fog back. Default: `on`. | Reveals the whole map to a faction until `reveal off` puts its own fog back. | `reveal p2 off` | Recorded as a cheat in single player. Local to your screen in multiplayer. | Available in space battles and single-player land skirmishes. Also available in multiplayer land battles. In multiplayer it needs the host's Allow cheats, takes only your own faction, sends nothing and changes only your screen. |
| `damage [shown]` | `ObjectsDamaged` | `shown`: `on` (also `true`, `1`) lets objects take damage again; `off` (also `false`, `0`) stops all damage. With no word the battle flips the switch itself, in command order; the echo says `toggled`. | Switches damage to every object on or off for the whole battle; the echo names the new state, or `toggled` when no word was given. | `damage off` | Journaled as a cheat command; replays repeat it exactly. The switch is read from executed orders. | In space battles and single-player land skirmishes, impacts use the setting at the start of their tick. A blocked hit is spent. On land the switch also covers ability self-damage. In space it blocks scripted damage and `kill` (`kill -silent` still removes). |
| `ceasefire [shown]` | none | `shown`: `on` (also `true`, `1`) holds every weapon of every unit, hardpoints included; `off` (also `false`, `0`) releases them. With no word the battle flips the switch itself, in command order; the echo says `toggled`. | Stops all weapons firing for the whole battle until switched off again. | `ceasefire on` | Journaled as a cheat command; replays repeat it exactly. | In space battles and single-player land skirmishes, fire stops or resumes on the next tick. Shots already in flight continue. |
| `victory <faction>` | none | `faction`: Faction: `me`, `p<N>` or the faction's own name. | Removes every object that is hostile to a faction (no deaths, no losses counted) and decides the battle in its favour at once, replacing a countdown that is running. | `victory p1` | Journaled as a cheat command; replays repeat it exactly. | Space battles only. A squadron goes with all its craft and a carrier with its passengers. The faction must be a playing one. |
| `endbattle [faction]` | `endgame` | `faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`. | Ends the battle at once in favour of a faction; nothing is removed. | `endbattle p2` | Journaled as a cheat command; replays repeat it exactly. | Space battles and single-player land skirmishes. Choose a player who can take orders. A running countdown is replaced. |
| `remove <type>` | `removeunit` | `type`: A unit type: the name or the text the suggestions show. | Removes the first object of a type, whoever owns it and whether or not you can see it, with no death. One object per command. | `remove <type>` | Journaled as a cheat command; replays repeat it exactly. | Space battles only. Lowest unit id first, by the object's original type (a deployed variant counts as the type it was bought as); a squadron goes with all its craft, a carrier with its passengers, and the last craft of a squadron takes its container. Only types you can also spawn are named. |
| `complete [player]` | none | `player`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`. | Makes the first paid build in each queue and each pad under construction due for normal completion. | `complete p2` | Journaled as a cheat command; replays repeat it exactly. | Choose a playing faction. The command can finish paid research in space battles and single-player land skirmishes. Normal limits and station requirements apply. The next entry takes its usual time. Call finished units from the reinforcement pool. Arrival, cooldown and capture timers stay unchanged. |
| `recharge [shown]` | none | `shown`: `on` (also `true`, `1`) or `off` (also `false`, `0`). With no word the battle flips the switch itself, in command order; the echo says `toggled`. | Abilities of your own units recharge at once for as long as it is on. | `recharge on` | Journaled as a cheat command; replays and saves repeat it exactly. The switch is read from executed orders. | Your own side only; an AI gains nothing. A recharge ends on the next tick. Weapon reload, planetary weapons, bombardment and pad cooldowns keep their time. Each battle starts with it off. |
| `instantbuild [shown]` | none | `shown`: `on` (also `true`, `1`) or `off` (also `false`, `0`). With no word the battle flips the switch itself, in command order; the echo says `toggled`. | Your own units, upgrades, research and pad structures finish at once for as long as it is on. | `instantbuild on` | Journaled as a cheat command; replays and saves repeat it exactly. The switch is read from executed orders. | Your own side only; an AI gains nothing. One entry per queue finishes each tick, through normal production. Prices, limits and prerequisites still apply. Call finished units from the reinforcement pool. Each battle starts with it off. |
| `speed <factor>` | `sp` | `factor`: 0.33, 0.67, 1, 1.5, 2 or 4. | Sets the battle speed. | `speed 2` | Presentation only: nothing is recorded as a cheat. In multiplayer it is the shared speed request. | No 4x step in multiplayer. |
| `selected` | none | none | Lists the selected units: id, name, faction and health. | `selected` | Local command: nothing is sent to the game, so nothing is recorded or saved. | Only units you can see. |
| `balance [faction]` | `credits`, `bal` | `faction`: A player to list: `me`, `p<N>`, the slot number or the faction's own name. Default: every player. | Lists every player's credits: slot, name, human or AI, team. | `balance` | Local command: nothing is sent to the game, so nothing is recorded or saved. | Only where cheats are permitted, because it shows the other players' money. A slot that takes no orders is listed only when you name it. |
| `debug_ids [shown]` | none | `shown`: `on` or `off`. | Shows the id of a hovered unit or structure. Off until switched on; with no argument it toggles. | `debug_ids on` | Draw-only and local to your screen: the game, saves and replays never see it. The switch itself is not saved. | Only where cheats are permitted. Every battle starts with it off. |
| `collision [shape] [shown]` | none | `shape`: `hull` (what a shot hits), `route` (what the movement planner keeps clear of) or `parking` (space: the room a ship keeps free at its destination); all three when left out.<br>`shown`: `on` or `off`; flips when left out. | Draws the collision shapes the simulation uses, each in its own colour: hull green (structures yellow, a hardpoint's own box pink), route blue (structures orange), parking violet. | `collision route on` | Draw-only and local to your screen: the game, saves and replays never see it. The switch itself is not saved. | Only where cheats are permitted, and only for objects you can see. Every battle starts with it off. |
| `navmesh [layer] [radius]` | none | `layer`: Left out, the drawing is switched on or off (`on` and `off` do the same by name). It then shows the last selected unit's class and radius, changes with every selection and keeps the last unit when the selection is cleared; before the first selection it draws nothing and says so. `sel` keeps the unit selected now. A movement class of the map shows that class. An unknown name lists the classes.<br>`radius`: With a class: the mover's radius, 0 to 1000 world units. Left out, the bare cells show. | Draws where the last selected unit can walk, by the cells the land path search uses: green open, yellow too tight for the unit, orange closed by an object, red closed by the map. It follows your selection, and buildings as they come and go. | `navmesh` | Draw-only and local to your screen: the game, saves and replays never see it. The switch itself is not saved. | Single-player land skirmishes only. Every battle starts with it off. |

<!-- END GENERATED: battle -->

### Movement settings

Type `movement` to list the current values. An asterisk marks a change from the start of the battle.
Use Tab to complete a setting and value, for example `movement formation on`. Changes apply to the next
order. Ships already moving keep their plan. `movement reset` restores the starting values, which depend
on the loaded mod and **Keep fleets together** (the host's option in multiplayer). Changes last only
for this battle and leave your saved options alone.

| Part | Values | Effect |
| --- | --- | --- |
| `routebox` | `file`, `off`, `missing_only`, `always` | The ship size route planning uses. `file` follows the loaded mod, `off` is the original rule, `missing_only` takes the model's size where the data gives none, `always` takes the model's size for every ship. |
| `parking` | `on`, `off` | Gives each ship a parking circle of its own, sized by the next two settings. |
| `hullfactor` | 0 to 10 | How much of the ship's size counts for its parking circle. |
| `turnfactor` | 0 to 10 | How much of the ship's turning circle counts for its parking circle. |
| `formation` | `on`, `off` | A group keeps its layout when it moves. |
| `groupdodge` | `on`, `off` | Ships of one group avoid each other under way. `off` lets them cross. |
| `formationturn` | `on`, `off` | The kept layout turns with the direction of travel. |
| `together` | `on`, `off` | The ships of a group pace themselves to arrive together. |
| `slowturn` | `on`, `off` | Ships slow down for turns and speed up again on the straights. |
| `minturnspeed` | 0.05 to 1 | The lowest speed in such a turn, as a share of top speed. |
| `scatter` | 1 to 100 | How far apart a group may stand and still keep its layout. |

## Land battle

In a campaign land battle you can use the general commands, `speed` and `selected`. In multiplayer,
`reveal` also works locally. The following additional commands apply to **single-player land skirmishes**.

- Use `money` and `balance` for credits. Use `complete` once or `instantbuild on` for continued production.
  Call finished companies from the reinforcement pool. Use `recharge on` for your units' abilities.
- Use `reveal` to see the map and `reveal off` to restore fog. Try `debug_ids` for IDs, `collision` for
  object shapes or `navmesh` (since 0.3.16) to see where the last selected unit can walk.
- Use `heal` or `kill` on a selection or visible unit ID. A squad counts as one target.
  `damage off` also blocks `kill`. `ceasefire on` stops firing, including from bunkers, but shots in flight continue.
- `endbattle` awards your team the win. `endbattle p2` awards it to player 2's team.
  Units on the ground stay there and groups in transit never land.

### Spawning on land

Type `spawn` followed by a space and press Tab for eligible companies and structures.
For a structure, point at the centre of a clear build pad. The finished structure occupies the pad
and cannot be sold or used to buy units. Income sources and mobile builder sites are excluded.

For a company, point at open ground. Use `su <type> 1 p2 cursor` to place one for player 2.
The whole company must fit, including its population cost. Units use the nearest free spot if the
cursor is over an obstacle. Neither player needs to see the point. No credits or pool entry are spent.
For mounted heroes, use the company name. Spawning leaves build limits and research requirements
unchanged. Console units cannot capture points, enter garrisons or take passengers.
