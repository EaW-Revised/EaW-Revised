# Debug console: battle commands (phase 1)

The commands of a skirmish battle and of a battle inside a campaign. Each one that changes the battle is a tactical debug
command (replay opcode 55, [replay format](replay-format.md)): the console resolves names on this machine, then queues a
typed command through the battle's normal command path. A battle accepts it only when its agreed setup permits debug
commands (replay header tag 21); a single-player skirmish permits them from the start, and using one marks the battle
(Load list marker, `CHEATS` label, results screen line). Code: `src/presentation/console/battle.cpp`; verbs 100 to 112 in
`docs/registries/console-verbs.json`.

| Command | Aliases | Arguments | Effect |
|---|---|---|---|
| `money` | `cash`, `$` | `<amount> [faction=me]` | Adds credits to any player's ledger: a teammate or an enemy, a human or an AI. A negative amount takes credits away (a balance stops at zero). The amount is a whole number, at most 1,000,000,000 either way. |
| `balance` | `credits`, `bal` | `[faction]` | Lists every player's credits with slot, name, human or AI and team; with a faction, only that one. Local: nothing is queued. |
| `spawn` | `su` | `<type> [count=1] [faction=me] [x y / cursor / camera]` | Creates one eligible company or fixed-pad structure in a single-player land skirmish. In space it creates up to 50 units in a centred grid, 250 world units apart. The cursor is the default point. |
| `kill` | `destroy` | `[sel / id=sel] [-silent]` | Destroys the selected or named unit: damage far beyond any hull, so it dies as in combat. An ability or retreat that changes how much damage the unit takes makes no difference, except that a unit that takes none at that moment survives. Space battles and single-player land skirmishes. On land a squad is one target: every body of it dies, and a building's occupants fare as when combat destroys it. `-silent` removes the unit with no death, in space only. |
| `movement` | none | `[part value]` or `reset` | Lists space movement rules. A star marks a value changed since the battle began. Only the host in multiplayer. |
| `heal` | none | `[sel / id=sel]` | Restores the selected or named unit to full hull and shields, whoever owns it. A squad or squadron is one target: every living member is healed. Every hardpoint is back at full health, a destroyed one too: it works again, its model part shows and its damage effects end. One that waits for its paid repair is repaired at no cost. Space battles and single-player land skirmishes. **Deliberate difference from the original (the project owner's order) (legacy EAWR-13537):** its console has no such command, and no healing there brings a destroyed hardpoint back. Every other healing in this game keeps that rule. |
| `reveal` | `fow` | `[on / off] [faction=me]` | `on` (the default; also `true`, `1`) reveals the whole map to a faction. `off` (also `false`, `0`) puts the faction's own fog back: every cell its own units hold shows and no other does, with no extra revealed cell; a cell of a lost unit that was still fading is fogged at once. `reveal` again re-reveals. The word may stand before or after the faction. Land battles take it too. |
| `endbattle` | `endgame` | `[faction=me]` | Ends a space battle or single-player land skirmish immediately for a player who can take orders. Replaces a running countdown and leaves surviving units in place. |
| `complete` | none | `[player=me]` | Finishes the first build in each of the player's two build queues (units, upgrades) and each structure it is building on a pad, through the normal production rules: the entries are made due now and the same tick's services finish them, so a unit joins the reinforcement pool and an upgrade is held by its station; the next entry of a queue starts its own normal build time. Reinforcement arrival, ability cooldowns and capture timers are untouched. Available in space battles and single-player land skirmishes. On land, supported paid research takes effect after combat and before the landing pass. Eligible console companies and landed members inherit held bonuses. The command cannot unlock disabled cards. |
| `recharge` | none | `[on / off]` | A standing switch for your own side. While it is on, every running ability recharge of your units ends on the next tick, the rule the original's `complete` uses once for the selected units (RCC-101). With no word the session flips it. Weapon reload, planetary weapons, station manual fire, bombardment and pad cooldowns keep their time. Space battles and single-player land skirmishes. |
| `instantbuild` | none | `[on / off]` | A standing switch for your own side: what `complete` does once, done every tick after the tick's own orders. A queue finishes one entry per tick, a structure on a pad as soon as its site stands. With no word the session flips it. Prices, limits and prerequisites apply as usual. Space battles and single-player land skirmishes. |
| `damage` | `ObjectsDamaged` | `[on / off]` | Toggles damage or sets it explicitly. In space battles and single-player land skirmishes a projectile reads the damage setting at the start of its impact tick. A blocked hit is spent. |
| `ceasefire` | none | `[on / off]` | Toggles the hold on all weapons or sets it explicitly. In space battles and single-player land skirmishes the change applies next tick. Shots in flight continue. |
| `collision` | none | `[hull / route / parking] [on / off]` | Draws the simulation's own collision shapes on this screen (below). Nothing is queued. |
| `navmesh` | none | `[layer / sel / on / off] [radius]` | Land: switches the drawing of the path grid for the last selected unit on this screen; a class name, `sel`, `on` and `off` work too (below). Nothing is queued. |
| `speed` | `sp` | `<factor>` | Sets the battle speed: 0.33, 0.67, 1, 1.5, 2 or 4 times. Presentation only; nothing is queued. |

`recharge` and `instantbuild` belong to the player who typed them and name no other. They act from the tick after the order. Each battle
starts with both off, also inside a campaign. They pause while an AI plays that side, for example after its player left.

Names come from the loaded content: factions as `me`, `p<N>` or the faction's own name; types by their name; units by the
numeric id of a unit the local player can see (`sel` is the current selection). `kill` and `heal` require visibility. On land a squad goes by its own id, the one a click selects.

On land the typed command creates one complete company or one supported structure. In a local skirmish, Tab also lists eligible
mobile companies from the mounted game and mods beyond the starting forces and production menus. It shows
the company's display name when available. For example, `su Darth_Team_Land_MP` requests the stock hero company
at the cursor. Each physical member needs a drawable model and the company must fit in one creation reference block.
For a model-less hero with a valid `Unique_Ground_Unit`, the vehicle takes the model slot and population share.
The hero rides aboard with a separate entity ID. Only the vehicle and its command wrapper take script references.
A company whose purchase card cannot be bought is offered too. Companies with unsupported passengers stay excluded.
Tab also lists loose mobile bodies, placed as a single object without a population charge, and structures with a
drawable model and a footprint (authored hard extents, else the model's collision box for a map obstacle), which can
stand on open ground without a pad. A structure with
abilities, income, a healing range or population room is offered too and works for its owner like a bought one. Left out are
unfinished `UC_` objects, build pads, reinforcement points, scripted structures and spawners, structures that respawn, and
those whose starting units a map script releases. An
occupied point refuses a structure, and so does a cliff, water, obstacle or otherwise impassable cell anywhere under a
structure's footprint. A loose body or free-standing structure faces the map origin, as in the original;
a whole company keeps its owner's reinforcement facing.
The viewer creates model slots for the new members when they appear. A console entry grants no purchase card.
Purchase prerequisites and limits still govern production. A console unit cannot supply a prerequisite, occupy
a production slot or sell units from its own menu.
Company placement requires the owner's free population. Each member takes its slot at the given point, or the first free
spot of the original's search around it. As in the original, a spot is free when the cell under its centre is Clear and
its model box meets no other mobile body, so a wide unit can stand close to a wall. The original starts every member of a
company from the point itself; ours starts each from its slot.
A console spawn needs no reinforcement zone.
The console needs no sight of the point: neither fog of war of the typist nor of the new owner refuses a spawn.
A completed structure ID shared with a company, physical member or mounted passenger excludes both choices.
The first occupant of a pad blocks an overlapping placement even within the same tick.
A pending outcome or an unfinished landing blocks creation. The order spends no credits or pool token.
Console creations cannot influence capture, host a garrison or board one. Hidden occupants cannot retain their
creation references on restore.
A normal company of the same type keeps its ordinary garrison rules. This is a typed extension of RCC-031 without armed clicks.

For a fixed build pad, choose the completed structure's name. The pad must offer that result to the owner's faction.
Aim within its hard footprint. The site needs no sight. Occupied, blocked or cooling pads and pads
with an earlier build request refuse the order. The structure uses the pad's attachment and collision body.
It locks capture on that pad until removal and follows the ordinary child and parent destruction rules.
It pays its owner, adds population room, heals and uses its abilities like a bought one. It cannot produce, sell or
yield a refund. Tab omits scripted spawners and results without drawable models or a bound pad footprint.

In space a spawned unit is simulated, selectable, controllable and drawn like any other, for any owner and any type: no faction
or purchase-row gate sits on the spawn or draw path. Cross-faction spawn is allowed: an Imperial type for a Rebel player and the reverse, in any mod chain. Each created entity
(a squadron's craft included) carries the console's own script reference in the journalled order, and every peer's viewer
reads it from the snapshot and gives that entity a model, outside the per-frame arrival budget. In multiplayer each player
(each seat, where a side is shared) has its own block of references, so two players who spawn at the same moment both get their
units. A further unit of a type whose owner already has its
model copies it in the frame it appears. The first one during a battle is read on a worker and composed over frames, so it is on the field (simulated) for a
moment before it is drawn; the craft of a spawned carrier wait for their model the same way. godot.log carries one
`console spawn drawn` line per model slot grown for it (a carrier's craft print `entity=0 carrier_craft=1`). A type that names no space model,
or one whose file the content does not hold, is refused, as the original creates nothing for it (`No model for this type in the
loaded content, so nothing is created`). A hero company is asked for the ship it arrives in, and a squadron for its craft. A
variant whose base type is missing but whose own model is there still spawns, and the console adds that it is simulated but not
drawn because its base type is missing; the original draws such a type as an inert hull (RCC-031b). The demand belongs to the spawned entity alone, so a later purchase of the same type from a build menu is gated
as usual (purchase row and arrival budget). Because the mark rides in the journalled order, a spawn typed by one peer of a LAN
battle is drawn on every peer, and a replay of the journal draws it too.

`reveal` and `reveal off` are one replay command (opcode 21, mode word 0 or 1, [replay format](replay-format.md)), recorded and
replayed like the other debug commands; a battle inside a campaign takes them through the same console once it is attached.

A command that cannot run says why with the console's error keys; a creation the factory cannot make (a type that is not
spawnable, a faction with no ledger) is rejected in the battle log and never ends the battle.

In a battle inside a campaign the types `spawn` offers are not limited to the galactic tech level or to what the battle's own forces
and menus reach: a battle that permits debug commands and wants the console (every local game in the viewer; an online game with the host's cheats flag) also binds every other type of the campaign's loaded content as
lookup-only content (no roster, victory or rule list takes it in), the same on every peer, so any type the factory can create
(a squadron, a craft or a type with a footprint, never an upgrade) can be spawned for any player of the battle. Normal production is unchanged.

## Collision shapes and the land path grid (`collision`, `navmesh`)

Two draw-only overlays (legacy EAWR-12420), off until typed and never saved. They read copies of the simulation's own data
(`include/eawr/platform/collision_debug_overlay.hpp`) under a try-lock, like the F4 movement overlay
([land live view](land-live-view.md)), and use the same mesh; no command, replay, save or hash changes. Like
`debug_ids`, they need the permission for debug commands. `collision` draws only objects the player can see.

`collision` draws up to three shapes per object, each switched by name:

| Shape | Space | Land | Colour |
|---|---|---|---|
| `hull` | The box a shot tests, placed with yaw, pitch and roll: the model's collision box (DG-31), or the box around its collision meshes (DG-36). Each hardpoint with its own collision mesh has its own box; a destroyed attached model's box goes away. A small craft also shows the world-aligned box of its second test (DG-37). | The same. An object inside another one has none. | green, structures yellow, hardpoints pink, the craft's second box dim |
| `route` | What the path search measures against (AV-04). It is a **rounded curve, not a rectangle**: the X half extent along the heading blends into the Y half extent across it by the squared cosine. A ship without custom extents takes X from its beam and Y from its length (AV-05), so a long ship shows two lobes across its hull, not along it. That is the rule, not a drawing error. An obstacle has equal extents, so it is a circle, on its own centre offset (WHZ-05). The dimmed rectangle shows the half extents behind the curve. The curve follows the straight segment between the tracking window's predictions (AV-03, PC-09). On a turn it can point away from the hull or move off the ship's current position. The parking circle stays on the ship. | The disc two bodies test while one moves (WLPA-82). When two idle bodies meet and one is a container, both dim boxes count (WLPA-95). A formation squad shares one body. Each generic team member has its own. Idle pairs with a build pad are skipped. A structure shows the grid cells it closes. | blue, structures orange |
| `parking` | The circle a group slot or an attack position keeps free for the ship (FM-04, OR-28), with its present speed and turn rate. A single ship's plain move uses a smaller one: its soft radius times `OccupationRadiusCoefficientSpace` (AV-19). | none | violet |

The collision meshes themselves are triangles; the overlay draws the boxes around them. The shield mesh is not drawn.

`navmesh` draws the cells of the committed land grid for one movement class and one mover radius, by the path search's own
test (LP-03): **green** cells may hold a mover's centre, **yellow** cells admit the class but not the radius around them,
**orange** cells are closed by an object and **red** ones by the map. Hills, models and units hide the cells behind them; only
orange shows through, because the object that closes those cells stands on them.

| Form | What it draws |
|---|---|
| `navmesh` | Switches the drawing on or off. On, it follows the **last selected unit**: its class and radius, new with every selection, and kept when the selection is cleared or a building is selected. With several units selected it takes the last one of the selection. If no unit was ever selected, nothing is drawn and the console asks for a selection; the first one then shows. |
| `navmesh on`, `navmesh off` | The same switch, by name. |
| `navmesh sel` | Keeps the last unit in the current selection even when the selection changes. |
| `navmesh <class> [radius]` | One of the map's movement classes, with an optional mover radius. An unknown name lists the classes. A flying class admits almost all ground and `BombingRun` all of it, so those maps are green throughout. |

The console names the class it draws; classes that admit the same ground are named together. A unit's class and radius come
from its squad's path request, which the squad has from its creation, before any order, and keeps after its widest member dies.
The drawing follows the grid when a building or blocker comes or goes. Other units are not in this grid: they meet as bodies (`collision route`).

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

## Space movement

Run `movement` to see the current rules. Tab completes part names and choices. For example, `movement formation on` keeps the fleet layout and `movement groupdodge off` lets members cross. Changes apply to the next order or search. Ships already in flight keep their plans. `movement reset` restores this battle's file and toggle values. Nothing changes in player settings. The command needs cheat permission and only the host can use it in multiplayer.

| Part | Values |
|---|---|
| `routebox` | `file` restores per-type rules. `off`, `missing_only` and `always` override them for eligible types. Fog and approach distances follow the override. Target range stays fixed. |
| `parking`, `formation`, `groupdodge`, `formationturn`, `together`, `slowturn` | `on` or `off` |
| `hullfactor`, `turnfactor` | 0 to 10 |
| `minturnspeed` | 0.05 to 1 as a share of top speed |
| `scatter` | 1 to 100 |
