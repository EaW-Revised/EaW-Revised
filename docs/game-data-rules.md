# Game data rules

Forces of Corruption was sold on disc, on GOG and on Steam. A Steam update later added a data patch (`Patch2.meg`); the older
editions do not have it. The engine is the same for all of them, so it states the gameplay corrections of that patch as rules of its
own and applies them when it loads the data.

- A rule states a **result**, not a change. On data that already has the result nothing happens, so a Steam copy stays as it is. No
  code asks which edition it runs on.
- Rules apply only to definitions and maps from the expansion's own archives (layer `expansion`, origin archive). A mod's file, or a
  loose file that the player put there, stays as its author wrote it. A mod that gives a planet three slots keeps three.
  This goes file by file: next to a mod, the rules hold for those of the game's files that the mod does not replace.
- The rules run once, in `load_catalog` (`src/data/game_data_rules.cpp`) and `load_map` (`src/assets/map_rules.cpp`). Everything
  after that reads the result.
- Nothing from the patch is in this repository: no file, no text and no list of its values. Where a value stands elsewhere in the
  player's own data, the rule takes it from there.

**Evidence** for every row: the objects and maps of the two editions as the game sees them, on the project's own copies (disc 2007,
Steam). `game_data_rules_stock` shows it again on any install; with `EAWR_COMPARE_GAME_ROOT` it names what still differs between two.

## Objects

| ID | Rule | Evidence |
|---|---|---|
| GDR-01 | A planet has at most two orbital structure slots. | The 2007 slots capped at two are Steam's for every planet |
| GDR-02 | An upgrade's ability-recharge bonus is a change, not a factor: a fraction `f` between 0 and 1 means `f - 1`. | The four Underworld recharge upgrades, the only objects with such a value |
| GDR-03 | A space upgrade (`US_`) is active in space battles, not in ground battles. | The cloaking and reinforced-structure upgrades are the only space upgrades that 2007 marks for the ground; Steam has none |
| GDR-04 | A space upgrade that strengthens every structure strengthens the ten Underworld star bases, campaign and skirmish. | The three reinforced-structure upgrades |
| GDR-05 | The Acclamator's right stern battery does the same kind of damage as its left one. | The two hardpoints are twins in all other values |
| GDR-06 | The Crusader gunship is a corvette, and its guns do corvette damage. | 2007 gives the ship no class and the guns no damage type |
| GDR-07 | The ion shot of the Underworld TIE Defenders recharges in 25 seconds. | The squadron's own value |
| GDR-08 | Rogue Squadron with Wedge comes back as a whole team. | 2007 already has this for Luke's squadron |
| GDR-09 | Luke's Jedi X-wing has the Lucky Shot of Red Squadron, does fighter damage (10) and runs its own unit AI. | 2007 names the ability on the ship but gives it no effect. The engine copies the ability from the player's Red Squadron |
| GDR-10 | The pirate captain's frigate has no bounty and no bribe price. It and the pirate leader's frigate leave a wreck of their own, a quarter of the model's size. | As a variant of the pirate frigate it inherits the prices in 2007, and a blank value does not remove an inherited one. The engine builds the ship and the wrecks from the player's own pirate frigate |
| GDR-11 | A barrage marker takes no damage. | The marker's own value |
| GDR-12 | A crushed pod walker explodes. | The two pod walkers (pirate and Hutt) |
| GDR-13 | The game's own list of object files is read in this order: the skirmish build pads come right after the star bases, and the Underworld's heroes (with the Disruptor squad), the props of the base game and the cinematics come last. | Both lists have the same files, and these are the only ones in another place. The AI compares units in this order: in an AI battle with an Underworld player the order changed which units one proposal named |

## Maps

| ID | Rule | Evidence |
|---|---|---|
| GDR-20 | No player owns these objects at the start: the satellite pads over Felucia and Muunilinst, the Hutt asteroid base in Bothawui, the outpost pad in Hoth and the abandoned sensor in Mandalore (the last three on the multiplayer maps). | The object's owner on the map. It is not a general rule: other Steam maps have such pads that belong to a player |
| GDR-21 | No ships stand on the multiplayer map Kamino. | In both editions no other multiplayer space map has placed squadrons |
| GDR-22 | A battle creates the objects of the maps of GDR-20 and GDR-21 in the reverse order of the 2007 file; on Kamino the backdrop comes first. | The order of equal objects in the two editions' files |

## Models

| ID | Rule | Evidence |
|---|---|---|
| GDR-30 | In the simulation the bones of two models, the Jedi cruiser (also the Hutts' Venator) and the Gargantuan, have their directions rounded to 1/8192 and their positions to 1/512, and the corners of their collision triangles come in one order. | The only two of FoC's models whose files differ between the editions (all models and animations compared). Their bones are the same up to 0.00002; every pair of differing values rounds to the same number, and the rounded bones pass the engine's check for square axes. In the Jedi cruiser the corners run the other way round; the hit test takes both faces. The rounding moves a bone by at most 0.0034 units |

GDR-30 is the one rule that changes a patched copy too: every copy rounds. Only these two models are rounded, so the values of all other
types stay exactly as they were. The picture is drawn from the file as it is.

## What stays different

These parts of the patch are numbers, layouts or files that only a patched copy has. The engine does not rebuild them, so an install
without the patch has the older ones:

- the second orbital structure position over Felucia, Fondor, Honoghr, Kuat and Muunilinst;
- the size of the Fondor map, and the attacker's and defenders' positions over Honoghr;
- the multiplayer space maps Dathomir and Yavin, the multiplayer land maps Dathomir and Utapau, and the ground of Byss and Fresia;
- V-wing icons, map previews, menu pictures and other things without effect on play.

The Rancor's ability to eat infantry, also with a Night Sister on it, is another matter: 2007 has the whole ability, but in a comment.
The engine does not have this ability yet ([WLAB-49](behaviour/walks/land-abilities.md)), so nothing in play differs today.

The content identity is still taken over the files as they are. Two editions therefore do not share saves, replays or multiplayer games.
