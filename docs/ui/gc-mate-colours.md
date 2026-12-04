# Campaign battle: the colours of several humans on one faction

Applies to this project's campaign battle (Galactic Conquest) when two or more human seats play one faction, and to the chips of those
seats in the galaxy map's Players list. Retail has no co-op campaign: the rule below follows how retail's multiplayer lobby gives
every player a distinct colour of the data's palette, and is a project design (owner rules 11-25, 12-02). Presentation only: nothing
here is simulated, saved or sent, no option and no XML tag exists for it, and every peer computes the same table from the admitted
roster, the lobby slot order and the data.

## One colour per player for the whole match

`gc_match_colours` (include/eawr/presentation/ui/gc_battle_colours.hpp) gives every human of a faction that has two or more humans
one colour, from the saved seats and the data only. The galaxy map's Players list shows this table for the viewer's own faction; other rows keep their faction colour. Every battle draws
the faction's own humans in it, so a player's colour is the same in the list, in every battle and on every peer. It is recomputed
only when the roster changes: a seat that left drops out and the next human takes its place (GCC-08).

Where a battle differs, by design: (a) the opponent still sees a faction's humans plain (viewer-relative, GCC-01); (b) a human who
joins another faction's side (a joiner) takes that side's next free colour in that battle, never its own faction's colour (owner
rule 11-28), so its colour can differ from its list chip; (c) when a human leaves, the table is recomputed for everyone, so the
others' colours can move up (GCC-08) and, because factions avoid each other's mate colours, a mate of another faction can change too.

## Rule

1. The faction's first human (lobby slot order, then seat ID) wears the faction's `Color` (Factions.xml). Then the faction's
   `Coop_Player_Colours` entries, if the data lists any (docs/behaviour/gc-coop-colours.md).
2. Every further human takes a colour of the data's multiplayer lobby palette, the `MP_Color_*` constants of GameConstants.xml (the
   mod's own palette). A palette colour is **free** when its CIELAB distance (deltaE 1976, sRGB, D65) to every colour in play is at
   least `gc_mate_min_delta_e`. Colours in play: the look (colour-off colour, `No_Colorization_Color`) of EVERY other faction of the
   match, human or computer, fighting or not; the faction's first colour; the colours already given to its humans and to the mates
   of factions before it (by player ID).
3. Of the free colours at least `gc_enemy_min_delta_e` from every other faction, find the smallest CIELAB hue angle gap to the first colour. Among colours within `gc_mate_hue_band_degrees` of that gap, choose the highest CIELAB lightness L*. This favours lighter colours without excluding dark ones; ties retain palette order. Every other faction counts as an enemy, ally or not.
4. If every free colour is near another faction's look, the free colour farthest from them. If no colour is free (the palette is
   smaller than the number of players), a shade of the faction's colour-off colour, the family used before the palette rule.
5. With no palette to read (a mod without `MP_Color_*`) the shades.
6. A faction with one human has no split colours: its chip and its units keep the faction's colour.

The match uses galaxy-level faction looks for both the list and battle, including when a battle look differs. Selection uses integer sRGB linear values in millionths, integer XYZ and a bisection cube root, Lab in thousandths, squared distances against squared thresholds, and CIELAB hue angles; lightness is a visibility proxy and does not guarantee contrast on every background. AI retains its prior co-op entry or shade. A joiner keeps its home faction chip while its battle units take the joined side's next free colour.

## Constants (project values, not retail data)

| Name | Value | Why |
|---|---|---|
| `gc_mate_min_delta_e` | 40 | The shade the owner called "a subtle change" is 30.9 from a pure red; the palette's own pale red beside it is 36.8; the palette orange is 57. |
| `gc_enemy_min_delta_e` | 50 | Above the first, so a mate that reads against every other faction outranks one that reads against the first player. |
| `gc_mate_hue_band_degrees` | 20 | Keeps colours near the closest hue while allowing a lighter choice, including purple instead of brown for stock Rebels against Underworld. |

## Scenarios (palette: Blue 78 150 237, Red 237 78 78, Green 119 237 78, Orange 237 149 78, Cyan 111 217 224, Purple 224 111 209, Yellow 224 215 111, Gray 109 75 5, Eight 65 129 42)

| Match | Humans of the faction | Colours |
|---|---|---|
| Stock Rebels with Empire and Underworld | 2 | Rebel red, Purple (previously Gray/brown) |
| Stock Empire with Rebels and Underworld | 2 | Empire blue, Purple |
| Stock Underworld with Rebels and Empire | 2 | Underworld yellow, Green (previously Eight) |
| Eligible palette contains only Gray | 2 | first colour, Gray (brown remains available) |
| Republic at War: Republic (252 1 1) against a blue faction (7 134 252) | 2 / 3 / 4 | red, then Orange, Gray (brown), Yellow |
| Same, the other faction wears 240 60 40 | 3 | red, Gray, Yellow (orange is within 50 of the enemy) |
| Same, an ally (or any other faction) wears orange | 2 | red, Purple |
| Two factions with two humans each (red, blue) and an orange computer faction | 2 + 2 | red, Purple; blue, Cyan |
| Two-colour palette, four humans | 4 | red, Green (blue is the enemy's), two shades |
| A mod palette of 200 200 10 and 10 200 200 | 3 | red, 200 200 10, 10 200 200 |
