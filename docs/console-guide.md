# Console guide

The console lets you give the game cheat and helper commands: add credits, create units, remove a fleet, give a planet
away, reveal the map, change the speed. This guide covers every command, where it works and what a game remembers about it.

The command tables below are generated from the project's console registry (`docs/registries/console-verbs.json`) and
checked by a guard, so they always list the commands the game really has. The text around them is written by hand.

Retail names include `$ 1000`, `TechLevel 3`, `RevealAll`, `viewall`, `FPS`, `kill` and `?`. Command names
match exactly, ignoring case; retail also accepts unambiguous prefixes (RCC-M03). `$` without an amount is refused
here rather than listing accounts, and `TechLevel` without an amount uses our `tech` default. `RevealAll` turns
on the galactic display reveal (and uses battle reveal in a battle); `viewall` uses our reveal command (a toggle in the galaxy and a one-way reveal in
battle), which differs from retail's AI-debug view. Numeric arguments are validated strictly here (RCC-M05).

RCC-101 `complete` makes the two queue fronts on each owned planet due at debug-verb intake; ordinary production service completes them in that frame. RCC-117 `victory` refuses an already pending winner; stopping a playing movie remains unsupported.

## Turning it on

- The console is on by default. Options > Tweaks has a **Developer console** switch; turn it off there if you never want it.
- Open and close it with the key left of `1` and below Esc (a backtick on US keyboards, a superscript 2 on AZERTY).
  It is the physical key, so every layout works. Esc closes it too.
  Options > Controls has a **Console key** row if you want another key. Only these keys can be chosen: the backquote key, F1, F2,
  F7, F8, F10, F11, F12, Pause, Scroll Lock and Print. A letter, a digit or F3 to F6 is refused.
- **Single player** (skirmish or campaign): cheats are permitted from the start. Nothing to switch on.
- **Multiplayer**: cheats are permitted only when the host allows cheats for the game when creating it. This cannot change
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

### Replays and saves

A cheat command is a normal order of the game: it is recorded in the replay and in the save, at the moment it
was applied. A replay or a loaded save therefore repeats the cheated game exactly. Local commands change only what you see
and are never recorded.

## Doing it for the opponent

Most commands take an optional faction, and the default is you. To act for another side, add the faction after the other
arguments:

- `spawn <type> <count> <faction>` creates units for that faction, for example `spawn X-wing 4 p2` in a battle or
  `spawn Victory_Star_Destroyer 2 p2 Corellia` on the galaxy map (the planet comes last).
- `money <amount> <faction>` gives credits to that faction on the galaxy map, for example `money 5000 p2`. In a battle
  `money` credits only your own faction for now.

Name the opponent by its player slot (`p1`, `p2`, ...) or by the faction's own name. There is no shortcut such as `enemy`;
`list` shows the names available.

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
| `money <amount> [faction]` | `cash`, `$` | `amount`: Whole credits; negative removes credits.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`. | Adds credits to a faction. | `money 5000 p2` | Journaled as a cheat command; replays and saves of the game repeat it exactly. | At most 1,000,000,000 credits either way per command; zero is refused. |
| `spawn <type> [count] [faction] [planet]` | `su` | `type`: A unit or fleet type the campaign can create.<br>`count`: How many, 1 to 50. Default: `1`.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`.<br>`planet`: A planet name, or `here` for the selected planet. Default: `here`. | Creates objects of a type in orbit around a planet. | `spawn Victory_Star_Destroyer 2 p2 Corellia` | One journaled entry per object; replays and saves repeat it exactly. | At most 50 per command. Only types the campaign knows how to create are offered. |
| `kill [target]` | `destroy` | `target`: A fleet or object id you can see, or `sel` for the selection. Default: `sel`. | Removes fleets or objects at once, without a battle. | `kill sel` | Journaled as a cheat command; replays and saves repeat it exactly. | At most 50 per command. Only objects you can currently see are offered. |
| `owner <planet> [faction]` | `conquer` | `planet`: A planet name or `here`.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`. | Gives a planet to a faction. | `owner Kuat me` | Journaled as a cheat command; replays and saves repeat it exactly. | Known limit: it changes the owner of the planet but does not yet run a full capture. |
| `tech [level] [faction]` | `techup`, `TechLevel` | `level`: The tech level to set.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`. | Sets a faction's tech level, raising its maximum when needed. With no level it adds one. | `tech 3` | Journaled as a cheat command; replays and saves repeat it exactly. | A negative level is refused. |
| `speed <factor>` | `sp` | `factor`: Galactic speed factor above zero. | Sets the galactic game speed through the same order the clock bar sends. | `speed 2` | Recorded like any speed change from the clock bar; it is not a cheat and does not mark the game. | The game applies its own speed limits. |
| `reveal [shown]` | `fow`, `RevealAll`, `viewall` | `shown`: `on` or `off`. | Shows the whole galaxy on your screen. With no argument it toggles. | `reveal on` | Draw-only and local to your screen: the game, saves and replays never see it. | Refused when more than one human plays. |
| `complete <player>` | none | `player`: Player or faction name. | Makes each owned planet queue front due for normal production. | `complete p1` | Journaled as a cheat command; replays and saves repeat it. | Normal production limits apply. |
| `victory <faction>` | none | `faction`: Player or faction name. | Forces victory after removing enemy units. | `victory p1` | Journaled as a cheat command; replays and saves repeat it. | Refused if a winner is pending; does not stop a playing movie. |

<!-- END GENERATED: galactic -->

Example session: `money 5000` adds 5000 credits and `tech` raises your tech level by one. (`owner` does not yet run a full
capture, so it is left out of this example.)

## Space battle

For now these commands work in a skirmish only. Battles fought during a campaign do not take them yet. A command that cannot run tells you why in the
console, and a creation the game cannot make is rejected in the battle log and never ends the battle.

<!-- BEGIN GENERATED: battle -->

| Command | Aliases | Arguments | What it does | Example | Replays and saves | Limits |
|---|---|---|---|---|---|---|
| `money <amount> [faction]` | `cash`, `$` | `amount`: Whole credits above zero.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`. | Adds credits to a faction's ledger for the rest of the battle. | `money 5000` | Journaled as a cheat command; replays repeat it exactly. | No negative amount. In the game it credits only your own faction. |
| `spawn <type> [count] [faction] [at]` | `su` | `type`: A unit type the battle can create.<br>`count`: How many, 1 to 50. Default: `1`.<br>`faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`.<br>`at`: Where: two numbers `x y`, `cursor` or `camera`. Default: `cursor`. | Creates units at a point; they stand in a centred grid 250 world units apart. | `spawn X-wing 4 p2 cursor` | Journaled as a cheat command; replays repeat it exactly. | Space battles only. At most 50 per command. Known bug: ships made this way in a skirmish battle may be invisible. |
| `kill [target] [-silent]` | `destroy` | `target`: A unit id you can see, or `sel` for the selection. Default: `sel`.<br>`-silent`: Remove the unit with no death. | Destroys a unit so that it dies as in combat; `-silent` removes it with no death. | `kill sel -silent` | Journaled as a cheat command; replays repeat it exactly. | Only units you can see. |
| `reveal [faction]` | `fow`, `viewall`, `RevealAll` | `faction`: Faction: `me`, `p<N>` or the faction's own name. Default: `me`. | Reveals the whole map to a faction for the rest of the battle. | `reveal` | Journaled as a cheat command; replays repeat it exactly. | Space and land battles both take it. |
| `speed <factor>` | `sp` | `factor`: 0.33, 0.67, 1, 1.5, 2 or 4. | Sets the battle speed. | `speed 2` | Presentation only: nothing is recorded as a cheat. In multiplayer it is the shared speed request. | No 4x step in multiplayer. |

<!-- END GENERATED: battle -->

Only the types the battle can create are offered for `spawn`. `speed` accepts 0.33, 0.67, 1, 1.5, 2 and 4.

## Land battle

`money`, `kill`, `reveal` and `speed` are the same commands as in the space battle table above. `spawn` is a space battle
command: in a land battle it is refused. `reveal` works in land battles as well.

## Skirmish

A skirmish battle uses the space and land battle commands above. A single-player skirmish permits cheats from the start, and
the first cheat command marks the battle (Load list marker, CHEATS label, a line on the results screen).

- `money` credits only your own faction. Another faction's money belongs to its own controller.
- Each command goes onto your order queue like any order, so a replay of the skirmish repeats it.
- Replays and watched battles take no commands.

## Multiplayer

- Every command is refused unless the host allowed cheats when creating the game. Without that the console does not open in a
  multiplayer battle.
- When the host allowed cheats, every player can use the commands of this guide. Commands travel as normal orders, so all
  players see them applied at the same moment and every machine stays in step.
- The first cheat marks the game for everyone.
- `speed` is the shared speed request; there is no 4x step in multiplayer.
- `reveal` in the galaxy is refused when more than one human plays.

## Known limits

- Battle commands work in skirmish only for now. In a battle fought during a campaign the console says cheats are not
  permitted; that is not supported yet.
- `owner` changes the owner of a planet but does not yet run a full capture.
- Ships made with `spawn` in a skirmish battle may be invisible for now.
- The console says cheats are not permitted while a game loads, on the results screen and in a replay.
