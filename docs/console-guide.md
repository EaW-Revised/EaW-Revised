# Console guide

The console lets you give the game cheat and helper commands: add credits, create units, remove a fleet, give a planet
away, reveal the map, change the speed. This guide covers every command, where it works and what a game remembers about it.

The command tables below are generated from the project's console registry (`docs/registries/console-verbs.json`) and
checked by a guard, so they always list the commands the game really has. The text around them is written by hand.

Retail names include `$ 1000`, `TechLevel 3`, `RevealAll`, `FPS`, `kill` and `?`. Command names match exactly,
ignoring case; the original also accepts unambiguous prefixes. `$` without an amount is refused here rather than listing
accounts, and `TechLevel` without an amount uses our `tech` default. `RevealAll` turns on the galactic display reveal
and uses battle reveal in a battle. The original's `viewall` is an AI debugging view and is not available here. Numeric
arguments are validated strictly. Factions can be named by their number, such as `1`, as well as `p1` or their name.

`complete` finishes the first build in each queue on every planet owned by the player through normal production rules.
In a space battle it does the same for the faction's battle queues (units and upgrades) and for a structure it is building on a pad;
the player is optional there (you).
`instantbuild` keeps that effect on for your own builds until you switch it off, on the galactic map and in battle, each with its own switch.
`recharge` does the same for your units' abilities in battle.
`victory` refuses a command when a winner is already pending; it does not stop a playing movie.

## Planned AI diagnostics

AI logging (`ai log`, `ai filter`) and the tactical AI view (`ai view`) are planned and are not available yet.
The logging detail selected will apply when the next AI host starts; changing it during a session will not change that
session's tracing. Galactic AI pages, `ai perception`, and `ai suspend` also remain future work: runtime tracing
switches and fuller galactic AI diagnostics are planned.

## Turning it on

- The console is always there; there is nothing to switch on. It does nothing until you open it.
- Open and close it with the key left of `1` and below Esc (a backtick on US keyboards, a superscript 2 on AZERTY).
  It is the physical key, so every layout works. Esc closes it too.
  Options > Controls has a **Console key** row if you want another key. Only these keys can be chosen: the backquote key, F1, F2,
  F7, F8, F10, F11, F12, Pause, Scroll Lock and Print. A letter, a digit or F3 to F6 is refused.
- **Single player** (skirmish or campaign): cheats are permitted from the start. Nothing to switch on.
- **Multiplayer**: cheats are permitted only when the host allows cheats: in the game room, before Start, the host opens
  **Advanced** and ticks **Allow cheats** (off in every new room). A loaded game keeps the setting it was saved with. This cannot change
  once the game has started. Without it every command is refused, and the console does not open in a multiplayer battle.
- In the input line: Enter runs the command, Tab completes a word (Shift+Tab goes back), Up and Down recall your history,
  PageUp and PageDown scroll, Ctrl+L clears. The game keeps running while the console is open.
- Names are not case sensitive. Put a name with spaces in double quotes.

### The CHEATS marker

The first cheat command that a game applies marks the whole game as cheated:

- a **CHEATS** label shows on the galactic top bar, or in the battle;
- the save's row in the Load list shows it;
- the results or victory screen says that cheats were used.

The mark stays in the save and cannot be removed. A game where you only used local commands (`help`, `list`, `speed`,
`reveal` in the galaxy and so on) is not marked.

A multiplayer game whose host allowed cheats is marked from its start, even if nobody uses one: every player sees **Cheats allowed**
on the galaxy map and in each battle (**CHEATS** once one was used), the save's row shows the marker, and the results say that cheats
were allowed.

### Replays and saves

A cheat command is a normal order of the game: it is recorded in the replay and in the save, at the moment it
was applied. A replay or a loaded save therefore repeats the cheated game exactly. Local commands change only what you see
and are never recorded.

## Doing it for the opponent

Most commands take an optional faction, and the default is you. To act for another side, add the faction after the other
arguments:

- `spawn <type> <count> <faction>` creates units for that faction, for example `spawn X-wing 4 p2` in a battle or
  `spawn Victory_Star_Destroyer 2 p2 Corellia` on the galaxy map (the planet comes last).
- `money <amount> <faction>` gives credits to that faction, for example `money 5000 p2`, on the galaxy map and in a battle
  alike. A negative amount takes credits away; a balance stops at zero.

Every command that targets a player takes ANY slot: you, a teammate or an enemy, a human or an AI. Name it by its player
slot (`p1`, `p2`, ...), by the bare slot number (`2`) or by the faction's own name when only one slot has it (two slots of
one faction need the slot number). There is no shortcut such as `enemy`. The suggestions, the lists and `balance` label
every slot the same way, `p2 New Republic (AI, team 1)`; `list` shows the names available. The only refusals are the
slot that does not exist and, in a battle, a slot that takes no orders (a neutral or background side).

`balance [player]` (aliases `credits`, `bal`) lists every player's credits, one line a player: slot, name, human or AI
(and team in a battle). It sends nothing. It works only where cheats are permitted, since it shows the other players' money.

### Which commands take a player

| Command | Where | Who it accepts | Refusal | Note |
|---|---|---|---|---|
| `money`, `cash`, `$` | skirmish, campaign battle, galaxy | any slot | a slot that does not exist; in a battle, a slot that takes no orders | Includes single-player land skirmishes. |
| `spawn <type> [count] [faction]` | skirmish, campaign battle, galaxy | any slot | a slot that does not exist; in a battle, a slot that takes no orders | The unit's owner is the named slot. Single-player land skirmishes take one company or one eligible fixed-pad structure. |
| `reveal [faction]` | skirmish, campaign battle | any slot (the reveal is that slot's own fog) | a slot that does not exist | In the galaxy `reveal` shows the whole map on your own screen only (draw-only), so it takes no player. |
| `victory <faction>` | space battle, galaxy | any slot | a slot that does not exist; in a battle, a slot that takes no orders | The named slot wins; every hostile object goes. |
| `endbattle [faction]` | space battle, single-player land skirmish | any playing slot | a slot that does not exist or takes no orders | The named slot wins and units stay in play until the result. |
| `tech [level] [faction]` | galaxy | any slot | a slot that does not exist | |
| `owner <planet> [faction]` | galaxy | any slot | a slot that does not exist | |
| `complete <player>` | galaxy | any slot | a slot that does not exist | |
| `complete [player]` | skirmish, campaign battle | any slot | a slot that does not exist or takes no orders | Includes single-player land skirmishes. The player defaults to you. |
| `kill [target]` | space battle, galaxy | a unit or fleet by id, whoever owns it | an id you cannot see | Not a player target: units are named by id (`selected` lists the selected ones). |
| `heal [target]` | skirmish, campaign battle | a unit by id, whoever owns it | an id you cannot see | Not a player target, like `kill`. Includes single-player land skirmishes. |
| `damage`, `ceasefire`, `remove` | battle | no player | | Battle-wide switches. |
| `recharge` (battle only), `instantbuild` | skirmish, campaign battle, galaxy | no player | | Your own side only. Includes single-player land skirmishes. |
| `balance [player]` | skirmish, campaign battle, galaxy | any slot, or all of them | a slot that does not exist | Local: nothing is sent. |

## Naming things

| Argument | You can type |
|---|---|
| faction | `me`, `p1`, `p2`, ... (the player slot) or the faction's own name |
| planet | the planet's name, or `here` for the planet you selected |
| type | the name of a unit or fleet type from the loaded game or mod |
| unit or fleet | its number (shown by `list`), or `sel` for your current selection |

Tab completes names, and `list` shows what is available. Mods work as they do in play: the names come from the data that is
loaded.

## Commands that work everywhere

<!-- BEGIN GENERATED: core -->

| Command | Aliases | Arguments | What it does | Example | Replays and saves | Limits |
|---|---|---|---|---|---|---|
| `help [command]` | `?` | `command`: A command to explain. | Lists the commands you can use here, or explains one. | `help money` | Local command: nothing is sent to the game, so nothing is recorded or saved. | none |
| `list <kind> [prefix]` | `ls` | `kind`: What to list (for example `units` or `planets`).<br>`prefix`: Only names containing this text. | Lists the names the current game offers for an argument kind. | `list planets cor` | Local command: nothing is sent to the game, so nothing is recorded or saved. | none |
| `clear` | `cls` | none | Empties the console output. | `clear` | Local command: nothing is sent to the game, so nothing is recorded or saved. | none |
| `history [n]` | none | `n`: How many entries. Default: `20`. | Shows your last commands. | `history 5` | Local command: nothing is sent to the game, so nothing is recorded or saved. | none |
| `fps [enabled]` | `perf` | `enabled`: `on` or `off`. | Switches the performance overlay (the F3 overlay) on or off. With no argument it toggles. | `fps on` | Local command: nothing is sent to the game, so nothing is recorded or saved. | Skirmish and campaign only; the menus have no overlay. |
| `version` | `ver` | none | Shows the game version. | `version` | Local command: nothing is sent to the game, so nothing is recorded or saved. | none |
| `cheats` | none | none | Says whether cheats are permitted in this game and whether any have been used. | `cheats` | Local command: nothing is sent to the game, so nothing is recorded or saved. | Reports "no active game" on a menu. |

<!-- END GENERATED: core -->

## Galactic

These commands work on the galaxy map of a campaign. Objects and names are limited to what you can see.

<!-- BEGIN GENERATED: galactic -->

| Command | Aliases | Arguments | What it does | Example | Replays and saves | Limits |
|---|---|---|---|---|---|---|
| `money <amount> [faction]` | `cash`, `$` | `amount`: Whole credits; negative removes credits.<br>`faction`: Player: `me`, `p<N>`, the slot number or the faction's own name. Any slot works, teammate or enemy, human or AI. Default: `me`. | Adds credits to a faction. | `money 5000 p2` | Journaled as a cheat command; replays and saves of the game repeat it exactly. | At most 1,000,000,000 credits either way per command; zero is refused. |
| `spawn <type> [count] [faction] [planet]` | `su` | `type`: A unit or fleet type the campaign can create.<br>`count`: How many, 1 to 50. Default: `1`.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`.<br>`planet`: A planet name, or `here` for the selected planet. Default: `here`. | Creates objects of a type in orbit around a planet. | `spawn Victory_Star_Destroyer 2 p2 Corellia` | One journaled entry per object; replays and saves repeat it exactly. | At most 50 per command. Only types the campaign knows how to create are offered. |
| `kill [target]` | `destroy` | `target`: A fleet or object id you can see, or `sel` for the selection. Default: `sel`. | Removes fleets or objects at once, without a battle. | `kill sel` | Journaled as a cheat command; replays and saves repeat it exactly. | At most 50 per command. Only objects you can currently see are offered. |
| `owner <planet> [faction]` | `conquer` | `planet`: A planet name or `here`.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`. | Gives a planet to a faction. | `owner Kuat me` | Journaled as a cheat command; replays and saves repeat it exactly. | Known limit: it changes the owner of the planet but does not yet run a full capture. |
| `tech [level] [faction]` | `techup`, `TechLevel` | `level`: The tech level to set.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`. | Sets a faction's tech level, at most its own maximum in this campaign. With no level it adds one. | `tech 3` | Journaled as a cheat command; replays and saves repeat it exactly. | A negative level, or one past the highest level the game supports, is refused. |
| `speed <factor>` | `sp` | `factor`: Galactic speed factor above zero. | Sets the galactic game speed through the same order the clock bar sends. | `speed 2` | Recorded like any speed change from the clock bar; it is not a cheat and does not mark the game. | The game applies its own speed limits. |
| `balance [faction]` | `credits`, `bal` | `faction`: A player to list: `me`, `p<N>`, the slot number or the faction's own name. Default: every player. | Lists every player's credits: slot, name and human or AI. | `balance` | Local command: nothing is sent to the game, so nothing is recorded or saved. | Only where cheats are permitted, because it shows the other players' money. |
| `selected` | none | none | Shows the selected fleet: id, faction, planet and number of units. | `selected` | Local command: nothing is sent to the game, so nothing is recorded or saved. | The selected fleet only. A fleet on the move shows no planet, and a count you do not know is left out. |
| `reveal [shown]` | `fow`, `RevealAll` | `shown`: `on` or `off`. | Shows the whole galaxy on your screen. With no argument it toggles. | `reveal on` | Draw-only and local to your screen: the game, saves and replays never see it. | In multiplayer it needs the host's Allow cheats and changes only your screen. |
| `complete <player>` | none | `player`: Player or faction name. | Makes each owned planet queue front due for normal production. | `complete p1` | Journaled as a cheat command; replays and saves repeat it. | Normal production limits apply. |
| `instantbuild [shown]` | none | `shown`: `on` (also `true`, `1`) or `off` (also `false`, `0`). With no word the game flips the switch itself, in command order; the echo says `toggled`. | Everything you build or research on your planets finishes at once for as long as it is on. | `instantbuild on` | Journaled as a cheat command; replays and saves repeat it. A save made while it is on keeps it on. | Your own faction only; an AI gains nothing. One entry per queue finishes each tick. Prices, limits, prerequisites and room for ground units still apply. Battles have their own switch. |
| `victory <faction>` | none | `faction`: Player or faction name. | Forces victory after removing enemy units. | `victory p1` | Journaled as a cheat command; replays and saves repeat it. | Refused if a winner is pending; does not stop a playing movie. |
| `debug_ids [shown]` | none | `shown`: `on` or `off`. | Shows the id of a hovered planet or fleet. Off until switched on; with no argument it toggles. | `debug_ids on` | Draw-only and local to your screen: the game, saves and replays never see it. The switch itself is not saved. | Only where cheats are permitted. The galaxy map and a battle each have their own switch. |

<!-- END GENERATED: galactic -->

To find the id of a fleet for `kill`, select the fleet and type `selected`, or type `list fleets` for every fleet you can
see. Both read `id Faction @ Planet`, for example `4012 Galactic Empire @ Kuat`; a fleet on the move shows no planet.

Example session: `money 5000` adds 5000 credits and `tech` raises your tech level by one. (`owner` does not yet run a full
capture, so it is left out of this example.)

## Space battle

For now these commands work in a skirmish only. Battles fought during a campaign do not take them yet. A command that cannot run tells you why in the
console, and a creation the game cannot make is rejected in the battle log and never ends the battle.

<!-- BEGIN GENERATED: battle -->

| Command | Aliases | Arguments | What it does | Example | Replays and saves | Limits |
|---|---|---|---|---|---|---|
| `money <amount> [faction]` | `cash`, `$` | `amount`: Whole credits, 1 to 1,000,000,000; negative takes credits away.<br>`faction`: Player: `me`, `p<N>`, the slot number or the faction's own name. Any slot works, teammate or enemy, human or AI. Default: `me`. | Adds credits to any player's ledger for the rest of the battle; a negative amount takes them away. | `money 5000 p2` | Journaled as a cheat command under your own key, naming the player; replays repeat it exactly. | At most 1,000,000,000 credits either way per command; zero is refused and a balance stops at zero. A slot that takes no orders is refused. Includes single-player land skirmishes. |
| `spawn <type> [count] [faction] [at]` | `su` | `type`: A unit type the battle can create.<br>`count`: One on land, 1 to 50 in space. Default: `1`.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`.<br>`at`: Where: two numbers `x y`, `cursor` or `camera`. Default: `cursor`. | Places one eligible company in a single-player land skirmish. In space, places units on a grid 250 world units apart. | `spawn X-wing 4 p2 cursor` | Journaled as a cheat command; replays repeat it exactly. | In space, up to 50 units of any faction for any faction. On land, use Tab to find a company. The owner needs population room and free, passable, revealed ground for every member. Wait for pending landings to finish. No pool entry is spent. Console-created units cannot enter garrisons. |
| `kill [target] [-silent]` | `destroy` | `target`: A unit id (the suggestions read `id Name (Faction)`; `selected` lists the selected ones), or `sel` for every selected unit. Default: `sel`.<br>`-silent`: Remove the unit with no death. | Destroys a unit so that it dies as in combat; `-silent` removes it with no death. | `kill sel -silent` | Journaled as a cheat command; replays repeat it exactly. | Space battles and single-player land skirmishes. Only units you can see. On land a squad is one target and all its bodies die; the squad inside a building fares as when combat destroys the building. `-silent` is for space battles only. The echo names each unit it took. |
| `movement [part] [value]` | none | `part`: A rule name or `reset`.<br>`value`: Use Tab for choices. Numeric rules take decimal values. | Lists space movement rules, marks changed values with * and edits one rule at a time. | `movement routebox always` | Changes and resets are journaled. Listing sends nothing. | Space only. Cheats must be allowed. Only the host in multiplayer. |
| `heal [target]` | none | `target`: `sel` (the current selection) or the numeric id of a unit you can see. Default: `sel`. | Restores the selected or named unit to full hull and shields, with every hardpoint, a destroyed one too. | `heal sel` | Journaled as a cheat command; replays repeat it exactly. | Any unit you can see, whoever owns it. A squad or squadron is healed as a whole. A destroyed hardpoint stands and works again at full health; this is a deliberate difference from the original, where no healing brings one back. Space battles and single-player land skirmishes. |
| `reveal [faction] [shown]` | `fow`, `RevealAll` | `faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`.<br>`shown`: `on` (also `true`, `1`) reveals; `off` (also `false`, `0`) puts the faction's own fog back. Default: `on`. | Reveals the whole map to a faction until `reveal off` puts its own fog back. | `reveal p2 off` | Journaled as a cheat command (one replay command with a reveal or restore mode); replays repeat it exactly. | Space and land battles both take it. In multiplayer it needs the host's Allow cheats, takes only your own faction, sends nothing and changes only your screen. |
| `damage [shown]` | `ObjectsDamaged` | `shown`: `on` (also `true`, `1`) lets objects take damage again; `off` (also `false`, `0`) stops all damage. With no word the battle flips the switch itself, in command order; the echo says `toggled`. | Switches damage to every object on or off for the whole battle; the echo names the new state, or `toggled` when no word was given. | `damage off` | Journaled as a cheat command; replays repeat it exactly. The switch is read from executed orders. | In space battles and single-player land skirmishes, impacts use the setting at the start of their tick. A blocked hit is spent. On land the switch also covers ability self-damage. In space it blocks scripted damage and `kill` (`kill -silent` still removes). |
| `ceasefire [shown]` | none | `shown`: `on` (also `true`, `1`) holds every weapon of every unit, hardpoints included; `off` (also `false`, `0`) releases them. With no word the battle flips the switch itself, in command order; the echo says `toggled`. | Stops all weapons firing for the whole battle until switched off again. | `ceasefire on` | Journaled as a cheat command; replays repeat it exactly. | In space battles and single-player land skirmishes, fire stops or resumes on the next tick. Shots already in flight continue. |
| `victory <faction>` | none | `faction`: Faction: `me`, `p<N>` or the faction's own name. | Removes every object that is hostile to a faction (no deaths, no losses counted) and decides the battle in its favour at once, replacing a countdown that is running. | `victory p1` | Journaled as a cheat command; replays repeat it exactly. | Space battles only. A squadron goes with all its craft and a carrier with its passengers. The faction must be a playing one. |
| `endbattle [faction]` | `endgame` | `faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`. | Ends the battle at once in favour of a faction; nothing is removed. | `endbattle p2` | Journaled as a cheat command; replays repeat it exactly. | Space battles and single-player land skirmishes. Choose a player who can take orders. A running countdown is replaced. The original campaign command takes a numeric result slot and defaults to 0. |
| `remove <type>` | `removeunit` | `type`: A unit type: the name or the text the suggestions show. | Removes the first object of a type, whoever owns it and whether or not you can see it, with no death. One object per command. | `remove stormtrooper` | Journaled as a cheat command; replays repeat it exactly. | Space battles only. Lowest unit id first, by the object's original type (a deployed variant counts as the type it was bought as); a squadron goes with all its craft, a carrier with its passengers, and the last craft of a squadron takes its container. Only types you can also spawn are named. |
| `complete [player]` | none | `player`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`. | Makes the first paid build in each queue and each pad under construction due for normal completion. | `complete p2` | Journaled as a cheat command; replays repeat it exactly. | Choose a playing faction. The command can finish paid research in space battles and single-player land skirmishes. Normal limits and station requirements apply. The next entry takes its usual time. Call finished units from the reinforcement pool. Arrival, cooldown and capture timers stay unchanged. |
| `recharge [shown]` | none | `shown`: `on` (also `true`, `1`) or `off` (also `false`, `0`). With no word the battle flips the switch itself, in command order; the echo says `toggled`. | Abilities of your own units recharge at once for as long as it is on. | `recharge on` | Journaled as a cheat command; replays and saves repeat it exactly. The switch is read from executed orders. | Your own side only; an AI gains nothing. A recharge ends on the next tick. Weapon reload, planetary weapons, bombardment and pad cooldowns keep their time. Each battle starts with it off. |
| `instantbuild [shown]` | none | `shown`: `on` (also `true`, `1`) or `off` (also `false`, `0`). With no word the battle flips the switch itself, in command order; the echo says `toggled`. | Your own units, upgrades, research and pad structures finish at once for as long as it is on. | `instantbuild on` | Journaled as a cheat command; replays and saves repeat it exactly. The switch is read from executed orders. | Your own side only; an AI gains nothing. One entry per queue finishes each tick, through normal production. Prices, limits and prerequisites still apply. Call finished units from the reinforcement pool. Each battle starts with it off. |
| `speed <factor>` | `sp` | `factor`: 0.33, 0.67, 1, 1.5, 2 or 4. | Sets the battle speed. | `speed 2` | Presentation only: nothing is recorded as a cheat. In multiplayer it is the shared speed request. | No 4x step in multiplayer. |
| `selected` | none | none | Lists the selected units: id, name, faction and health. | `selected` | Local command: nothing is sent to the game, so nothing is recorded or saved. | Only units you can see. |
| `balance [faction]` | `credits`, `bal` | `faction`: A player to list: `me`, `p<N>`, the slot number or the faction's own name. Default: every player. | Lists every player's credits: slot, name, human or AI, team. | `balance` | Local command: nothing is sent to the game, so nothing is recorded or saved. | Only where cheats are permitted, because it shows the other players' money. A slot that takes no orders is listed only when you name it. |
| `debug_ids [shown]` | none | `shown`: `on` or `off`. | Shows the id of a hovered unit or structure. Off until switched on; with no argument it toggles. | `debug_ids on` | Draw-only and local to your screen: the game, saves and replays never see it. The switch itself is not saved. | Only where cheats are permitted. Every battle starts with it off. |
| `collision [shape] [shown]` | none | `shape`: `hull` (what a shot hits), `route` (what the movement planner keeps clear of) or `parking` (space: the circle a group slot or an attack position keeps free); all three when left out.<br>`shown`: `on` or `off`; flips when left out. | Draws the collision shapes the simulation uses, each in its own colour: hull green (structures yellow, a hardpoint's own box pink), route blue (structures orange), parking violet. | `collision route on` | Draw-only and local to your screen: the game, saves and replays never see it. The switch itself is not saved. | Only where cheats are permitted, and only for objects you can see. Every battle starts with it off. |
| `navmesh [layer] [radius]` | none | `layer`: Left out, the drawing is switched on or off (`on` and `off` do the same by name). It then shows the last selected unit's class and radius, changes with every selection and keeps the last unit when the selection is cleared; before the first selection it draws nothing and says so. `sel` keeps the unit selected now. A movement class of the map shows that class. An unknown name lists the classes.<br>`radius`: With a class: the mover's radius, 0 to 1000 world units. Left out, the bare cells show. | Draws where the last selected unit can walk, by the cells the land path search uses: green open, yellow too tight for the unit, orange closed by an object, red closed by the map. It follows your selection, and buildings as they come and go. | `navmesh` | Draw-only and local to your screen: the game, saves and replays never see it. The switch itself is not saved. | Land battles only, where cheats are permitted. Every battle starts with it off. |

<!-- END GENERATED: battle -->

Only the types the battle can create are offered for `spawn`. In a battle the suggestions show each faction as `slot Name`
(for example `2 Rebel Alliance`) and each unit type with the name the loaded game or mod shows for it next to the id the
command takes, so you do not have to know the ids. Type the id, or any unique start of the name (not case sensitive); a
start that two types share is refused with both listed. The echo names the unit and the faction, for example
`Sent to the battle: spawn 2 Corvette (TYPE_C) Rebel Alliance (p2)`.
Unit ids are listed the same way (`4012 Stormtrooper (Empire)`); type `selected` to see the ids, names, factions and health of the units you have selected, and `kill` with nothing after it destroys every one of them. `speed` accepts 0.33, 0.67, 1, 1.5, 2 and 4.

## Land battle

In a single-player land skirmish, use `money 5000` for yourself or `cash 5000 p2` for another player.
`$ -100 p2` takes up to 100 credits back. Check the result with `balance`, `bal p2` or `credits me`.

After buying a build, use `complete` or `complete p2` to finish the first paid entry in each of that player's
queues and any pad structures already under construction. Call in finished companies from the reinforcement pool.
Buy an available research card first. `complete` cannot grant an unavailable upgrade.
Use `instantbuild on` to finish everything you buy at once, and `recharge on` for abilities that are ready again at once.

`reveal` shows the map and `reveal off` restores your fog. You can also use `speed`, `selected` and `debug_ids`.

Use `endbattle p1` or `endbattle p2` to give that player's team the win immediately. With no player, your team wins.
`endgame` is an alias. Units already on the ground stay there. Groups still in transit never land.

Use `ceasefire on` to hold fire on both sides, including troops in bunkers. Shots in flight continue.
Use `damage off` to prevent damage while units keep firing. Both switches act from the next simulation tick.
`ceasefire off` and `damage on` restore normal combat. Omit the argument to toggle either setting.

Type `spawn ` and press Tab to see eligible companies and structures. For a structure, point at the centre of
a clear build pad and choose the finished structure's name. It occupies the pad and cannot be sold or used
to buy units. Income sources and mobile builder sites are excluded.

In a stock Rebel vehicle start, try
`spawn Rebel_Light_Tank_Brigade` over clear ground. The order needs
room for all five tanks and one company of population. Neither you nor the owner needs to see the point.
Units stand at the cursor, or at the nearest free spot when something is already there.
Use `su Rebel_Light_Tank_Brigade 1 p2 cursor` to place one for player 2 under that player's rules.
The order places the entire company or leaves the roster unchanged. It spends no credits or pool entry.
Eligible companies include mobile heroes and units you have yet to research. For a hero who rides in a
vehicle, use the company name. For example, `su General_Veers_Team` places the walker with its officer aboard.
Spawning one leaves your build limits and research requirements unchanged. Console units cannot capture
points, enter garrisons or take on passengers. Ordinary troops of the same type keep their usual rules.

`kill` destroys the selected or named squad, vehicle, walker, hero or building as combat does. Every body of a squad dies.
With `damage off` nothing dies.

Land refuses `kill -silent`, `remove` and `victory`.

## Skirmish

A skirmish battle uses the space and land battle commands above. A single-player skirmish permits cheats from the start, and
the first cheat command marks the battle (Load list marker, CHEATS label, a line on the results screen).

- `money` credits any player, an AI enemy or a teammate included; the order is always yours and names the recipient.
- Each command goes onto your order queue like any order, so a replay of the skirmish repeats it.
- Replays and watched battles take no commands.

## Multiplayer

- Every command is refused unless the host allowed cheats when creating the game. Without that the console does not open in a
  multiplayer battle.
- When the host allowed cheats, every player can use the commands of this guide. Commands travel as normal orders, so all
  players see them applied at the same moment and every machine stays in step.
- The game is marked for everyone from its start, see [the CHEATS marker](#the-cheats-marker).
- `speed` is the shared speed request; there is no 4x step in multiplayer.
- In multiplayer, `reveal` needs the host's Allow cheats and changes only your own screen: nothing is sent, saved or recorded.

## Known limits

- Battle commands work in skirmish only for now. In a battle fought during a campaign the console says cheats are not
  permitted; that is not supported yet.
- `owner` changes the owner of a planet but does not yet run a full capture.
- Ships made with `spawn` in a skirmish battle may be invisible for now.
- The console says cheats are not permitted while a game loads, on the results screen and in a replay.
