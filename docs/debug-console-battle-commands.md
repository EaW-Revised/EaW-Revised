# Debug console: battle commands (phase 1)

The commands of a skirmish battle and of a battle inside a campaign. Each one that changes the battle is a tactical debug
command (replay opcode 55, [replay format](replay-format.md)): the console resolves names on this machine, then queues a
typed command through the battle's normal command path. A battle accepts it only when its agreed setup permits debug
commands (replay header tag 21); a single-player skirmish permits them from the start, and using one marks the battle
(Load list marker, `CHEATS` label, results screen line). Code: `src/presentation/console/battle.cpp`; verbs 100 to 109 in
`docs/registries/console-verbs.json`.

| Command | Aliases | Arguments | Effect |
|---|---|---|---|
| `money` | `cash`, `$` | `<amount> [faction=me]` | Adds credits to any player's ledger: a teammate or an enemy, a human or an AI. A negative amount takes credits away (a balance stops at zero). The amount is a whole number, at most 1,000,000,000 either way. |
| `balance` | `credits`, `bal` | `[faction]` | Lists every player's credits with slot, name, human or AI and team; with a faction, only that one. Local: nothing is queued. |
| `spawn` | `su` | `<type> [count=1] [faction=me] [x y / cursor / camera]` | Creates one eligible company or fixed-pad structure in a single-player land skirmish. In space it creates up to 50 units in a centred grid, 250 world units apart. The cursor is the default point. |
| `kill` | `destroy` | `[sel / id=sel] [-silent]` | Destroys the selected or named unit: damage far beyond any hull, so it dies as in combat. `-silent` removes it with no death. Space battles only. |
| `reveal` | `fow` | `[on / off] [faction=me]` | `on` (the default; also `true`, `1`) reveals the whole map to a faction. `off` (also `false`, `0`) puts the faction's own fog back: every cell its own units hold shows and no other does, with no extra revealed cell; a cell of a lost unit that was still fading is fogged at once. `reveal` again re-reveals. The word may stand before or after the faction. Land battles take it too. |
| `endbattle` | `endgame` | `[faction=me]` | Ends a space battle or single-player land skirmish immediately for a player who can take orders. Replaces a running countdown and leaves surviving units in place. |
| `complete` | none | `[player=me]` | Finishes the first build in each of the player's two build queues (units, upgrades) and each structure it is building on a pad, through the normal production rules: the entries are made due now and the same tick's services finish them, so a unit joins the reinforcement pool and an upgrade is held by its station; the next entry of a queue starts its own normal build time. Reinforcement arrival, ability cooldowns and capture timers are untouched. Available in space battles and single-player land skirmishes. On land, supported paid research takes effect after combat and before the landing pass. Eligible console companies and landed members inherit held bonuses. The command cannot unlock disabled cards. |
| `damage` | `ObjectsDamaged` | `[on / off]` | Toggles damage or sets it explicitly. In space battles and single-player land skirmishes a projectile reads the damage setting at the start of its impact tick. A blocked hit is spent. |
| `ceasefire` | none | `[on / off]` | Toggles the hold on all weapons or sets it explicitly. In space battles and single-player land skirmishes the change applies next tick. Shots in flight continue. |
| `speed` | `sp` | `<factor>` | Sets the battle speed: 0.33, 0.67, 1, 1.5, 2 or 4 times. Presentation only; nothing is queued. |

Names come from the loaded content: factions as `me`, `p<N>` or the faction's own name; types by their name; units by the
numeric id of a unit the local player can see (`sel` is the current selection). `kill` requires visibility.

On land the typed command creates one complete company or one supported structure. In a local skirmish, Tab also lists eligible
mobile companies from the mounted game and mods beyond the starting forces and production menus. It shows
the company's display name when available. For example, `su Darth_Team_Land_MP` requests the stock hero company
at the cursor. Each physical member needs a drawable model and the company must fit in one creation reference block.
For a model-less hero with a valid `Unique_Ground_Unit`, the vehicle takes the model slot and population share.
The hero rides aboard with a separate entity ID. Only the vehicle and its command wrapper take script references.
Unavailable offers and unsupported passengers stay excluded.
Tab also lists loose mobile bodies, placed as a single object without a population charge, and structures with a
drawable model and a footprint (authored hard extents, else the model's collision box for a map obstacle), which can
stand on open ground without a pad. A structure that has
abilities, income, population, reinforcement or garrison rows is left out, as are unfinished `UC_` objects. An
occupied point refuses the order, and so does a cliff, water, obstacle or otherwise impassable cell anywhere under a
structure's footprint. A loose body or free-standing structure faces the map origin, as in the original;
a whole company keeps its owner's reinforcement facing.
The viewer creates model slots for the new members when they appear. A console entry grants no purchase card.
Purchase prerequisites and limits still govern production. A console unit cannot supply a prerequisite, occupy
a production slot or sell units from its own menu.
Company placement requires the owner's free population and free, passable, revealed ground for every member.
A console spawn needs no reinforcement zone.
The issuer and owner must both see the requested point and each physical placement when the order runs.
A completed structure ID shared with a company, physical member or mounted passenger excludes both choices.
The first occupant of a pad blocks an overlapping placement even within the same tick.
A pending outcome or an unfinished landing blocks creation. The order spends no credits or pool token.
Console creations cannot influence capture, host a garrison or board one. Hidden occupants cannot retain their
creation references on restore.
A normal company of the same type keeps its ordinary garrison rules. This is a typed extension of RCC-031 without armed clicks.

For a fixed build pad, choose the completed structure's name. The pad must offer that result to the owner's faction.
Aim within its hard footprint. The issuer and owner must see the site. Occupied, blocked or cooling pads and pads
with an earlier build request refuse the order. The structure uses the pad's attachment and collision body.
It locks capture on that pad until removal and follows the ordinary child and parent destruction rules.
It cannot produce, sell or yield a refund. Tab omits income sources, scripted spawners, unsupported ability
profiles and results without drawable models or a bound pad footprint.

In space a spawned unit is simulated, selectable, controllable and drawn like any other, for any owner and any type: no faction
or purchase-row gate sits on the spawn or draw path. Cross-faction spawn is allowed: an Imperial type for a Rebel player and the reverse, in any mod chain. Each created entity
(a squadron's craft included) carries the console's own script reference in the journalled order, and every peer's viewer
reads it from the snapshot and gives that entity a model, outside the per-frame arrival budget. A further unit of a type whose owner already has its
model copies it in the frame it appears. The first one during a battle is read on a worker and composed over frames, so it is on the field (simulated) for a
moment before it is drawn; the craft of a spawned carrier wait for their model the same way. godot.log carries one
`console spawn drawn` line per model slot grown for it (a carrier's craft print `entity=0 carrier_craft=1`). A type the loaded content has no model for still spawns, and the
console says so on the `Sent to the battle` line (`No model for this type in the loaded content, so it is simulated but
not drawn`). The demand belongs to the spawned entity alone, so a later purchase of the same type from a build menu is gated
as usual (purchase row and arrival budget). Because the mark rides in the journalled order, a spawn typed by one peer of a LAN
battle is drawn on every peer, and a replay of the journal draws it too.

`reveal` and `reveal off` are one replay command (opcode 21, mode word 0 or 1, [replay format](replay-format.md)), recorded and
replayed like the other debug commands; a battle inside a campaign takes them through the same console once it is attached.

A command that cannot run says why with the console's error keys; a creation the factory cannot make (a type that is not
spawnable, a faction with no ledger) is rejected in the battle log and never ends the battle.

In a battle inside a campaign the types `spawn` offers are not limited to the galactic tech level or to what the battle's own forces
and menus reach: a battle that permits debug commands and wants the console (a local game with Options > Tweaks > Developer console on, the viewer's default; an online game with the host's cheats flag) also binds every other type of the campaign's loaded content as
lookup-only content (no roster, victory or rule list takes it in), the same on every peer, so any type the factory can create
(a squadron, a craft or a type with a footprint, never an upgrade) can be spawned for any player of the battle. Normal production is unchanged.

## In the game (viewer attachment)

A skirmish battle, space or land, lends the console its facts while it takes orders (not while loading, on the results
screen, in a replay or a watched battle): the local player, the players, the types the factory can create, the units the
local player sees, the selection, the cursor and the centre of the view. The permission is the agreed setup's debug flag
with local play required on land. A single-player skirmish sets it. In multiplayer space battles the host must
allow cheats before the console opens. Each command goes onto the local player's order queue, the path every order takes, so the replay
and the other players see it like any order; `speed` changes the local pace (in multiplayer it is the shared speed
request, without the 4x step). After each command the console says what it sent (`Sent to the battle: money 5000 Rebel`).
`money` for another player is one order under the local player's own key that names the recipient (a battle cheat order,
opcode 57 kind 6), so any slot can be credited without borrowing its controller's key; crediting yourself with a positive
amount stays the plain credit grant. Single-player land skirmishes accept both forms. Code: `apps/viewer/src/viewer_host_console.hpp`, `BattleConsole` in `src/presentation/console/battle.cpp`.
A battle inside a campaign is not attached yet: its console says cheats are not permitted.
