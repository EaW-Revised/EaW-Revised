# Campaign battle co-op mate colours: the `Coop_Player_Colours` list (PROVISIONAL)

## Applicability

- Product: this project's campaign battle (Galactic Conquest) in a co-op game, several human seats (and allied AI) on one
  side. The default colouring is the owner's design (legacy EAWR-8355); the mod tag is the owner's proposal (legacy EAWR-8359).
- Source tags: **project** (an owner decision). Nothing here is a retail rule: the original game has no co-op campaign.
- **PROVISIONAL.** The tag names and shape may be renamed after the owner has tried them; no back-compat promise. A rename is
  one edit in `src/presentation/ui/minimap.cpp` (`read_coop_colours`), the registry rows and this note.

## Interface

- Input: Factions.xml, on the `Faction` object, next to `Color` and `No_Colorization_Color`:

  ```xml
  <Faction Name="Rebel_Alliance">
      <Coop_Player_Colours>
          <Coop_Player_Colour>0 128 128 255</Coop_Player_Colour>  <!-- 1st mate -->
          <Coop_Player_Colour>255 0 128</Coop_Player_Colour>      <!-- 2nd mate, alpha optional -->
      </Coop_Player_Colours>
  </Faction>
  ```

- Input: the campaign's seat table every peer shares (seat ID, faction, lobby slot, active), with the battle's controller
  policy applied, so a seat that leaves the battle turns inactive on every peer at the same tick.
- Input: the battle's controller policy (a seat's `binding.player` is the battle side it fights for), the faction look of each side
  (`Color`, `No_Colorization_Color`, the co-op list) and the battle teams.
- Output: the chip colour of each human seat in the galaxy map's Players list (the viewer's own side shows the same colours as its battle; every other row keeps the faction colour), and the hull tint, unit icon frame and minimap blip colour of each human seat (and allied AI seat) of the VIEWER's own battle
  side (`gc_side_colours`) (legacy EAWR-8355) (legacy EAWR-8359) (legacy EAWR-8822).

## Rules

The participant-coloured look exists for a SPLIT side only (legacy EAWR-8554) (legacy EAWR-8822), owner rule 11-28: the viewer's own battle
side has at least two active human seats. The side is the battle player a seat is bound to in the controller policy, so a joiner
from another faction (legacy EAWR-8337) is on the side it joined and counts as a human of that side, behind the side faction's own
humans (GCC-08), by seat ID. With fewer (single-player, story, a two-sided game with one human each; allied AI never count)
everything keeps the normal look: the 3D models, the minimap blips (even in player-coloured-units mode), the owner rows and the
identity frames. Spectators use the observed battle player's side. The other side stays plain on every viewer (viewer-relative,
GCC-01). The side's colours come from the side faction's data; a joiner's home faction colour is never used. The single switch
`gc_single_human_side_tinted` (off) would give a lone human the side's colour 1.

| Rule | Behaviour | Source |
|---|---|---|
| GCC-01 | Every enemy keeps its faction's own colour-off look, whatever the list says, on hull, icon frame and minimap. The main player of the viewer's side (GCC-08) takes the faction's COLOURED main team colour, the Factions.xml `Color` (Rebels: red), never a list entry; a faction without `Color` keeps the colour-off look. Only the other humans on the viewer's side (mates and joiners) take a list entry. | project (legacy EAWR-8355), owner correction 11-25 (legacy EAWR-8359) |
| GCC-02 | The list of the side's faction applies (a joiner draws from the joined faction's list). Entry n is the n-th mate: the faction's own human mates in slot order (GCC-08), then joiners by seat ID, then the side's AI seats, then allied AI of other factions on its team. | project (legacy EAWR-8359) |
| GCC-08 | The main player is the player at position 1 in the faction's lobby slot: the faction's active human seats ordered by lobby slot (the lobby's seat order, sealed into the roster), then seat ID (a co-op seat admitted mid-campaign joins behind the faction's players). Never the host and never the local seat, so every peer shows the same main player. Positions 2, 3... are the mates of GCC-02. When the first player leaves (its seat turns inactive), the next player becomes the first and takes the main colour; the rest move up one mate rank. A unit with no recorded controller counts as the main player's. | owner decision 11-25 (legacy EAWR-8359) |
| GCC-03 | Absent list, empty list, or a mate past the end of a shorter list: that mate takes a FREE colour of the multiplayer lobby palette (the GameConstants `MP_Color_*` colours retail gives each lobby player): at least a minimum CIELAB distance from every colour in play (the look of every other faction of the match, the faction's first colour, earlier mates), the one nearest in hue to the faction's first colour, not near another faction's look; the colour farthest from them when all are; then, with no free colour or no palette to read, the built-in shade family of the faction's colour-off colour (`No_Colorization_Color`) (legacy EAWR-8355). It is one colour per player for the whole match, the same in the galaxy Players list and in every battle: docs/ui/gc-mate-colours.md. | project (legacy EAWR-8359), owner rule 12-02 |
| GCC-07 | A unit follows its controlling seat: a gift re-tints it by GCC-01..03 and GCC-08 to the receiver's colour (main: team colour; mate: its entry or shade; enemy: colour-off look); a change of main player (GCC-08) re-tints the same way. | project (legacy EAWR-8355) (legacy EAWR-8359) |
| GCC-04 | Each entry is 3 or 4 integers 0-255 (R G B [A]); the alpha is ignored. | project (legacy EAWR-8359) |
| GCC-05 | Load check: a list is rejected whole when an entry is not a colour, when there are more than 7 entries, when two entries repeat the same RGB, or when an entry equals the faction's own `Color` or `No_Colorization_Color`. The diagnostic (`EAWR-UI-0331`) names the faction and the file, and that faction then uses GCC-03. Other factions are unaffected. | project (legacy EAWR-8359) |
| GCC-06 | Layers and submods: Factions.xml entries resolve as every faction definition does, a later definition of the faction replaces the whole definition, so the list is replaced as a whole for that faction only. | project (legacy EAWR-8359), MM-07 |

## Cases

- GCC-C1: a faction lists teal and pink; the faction's first player takes the faction's `Color`, the 1st human mate is teal, the 2nd pink,
  the 3rd a shade.
- GCC-C3: a mate gifts a unit to the main player: it turns from the mate's colour to the faction's `Color`.
- GCC-C4: two humans in one faction, the host at lobby position 2: both peers show the guest (position 1) in the faction's `Color` and the
  host in the 1st mate's colour.
- GCC-C5: the first player leaves mid-battle: on every peer the second turns to the faction's `Color`, the third to the 1st mate's colour, and their units with
  them.
- GCC-C6: a red faction with no list (Republic at War, `Color` 252 1 1) against a blue faction: the second human wears orange (237 149 78), the third brown, the fourth yellow, from the palette; before this the second was a pale red (253 77 77) that could not be told from the first player's red (docs/ui/gc-mate-colours.md).
- GCC-C2: a list of `5 5 5` and `5 5 5 255` is rejected (GCC-05); the faction's mates take shades.

## Unknowns

- Whether the owner wants the list per faction, per side or per seat colour once the shape is tried (hence PROVISIONAL).
- The participant-colours setting (`gameplay.gc_battle_colours`) no longer gates the campaign battle look (legacy EAWR-8822): a split side is
  tinted at the default settings. The workshop switch `EAWR_GC_ALLY_OWN_COLOURS` is gone.
- A battle without a published controller policy (no side has two humans) builds its table from the saved seats, each seat on its own
  lobby faction, so a co-op room never loses its colours.
