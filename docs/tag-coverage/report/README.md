# XML tag coverage

Generated from [statuses.json](../statuses.json). For how coverage is assessed, see the
[registry guide](../../tag-coverage.md). These are registry claims, not a runtime test of every tag.

Below the summary, counts are **(object class, tag) pairs**, not unique tag names or JSON rows.
A row shared by three classes contributes three pairs. All scopes are counted together.

## Where we stand

The game's XML files use **3,187 different tag names**. A tag name such as `Max_Speed` appears on many kinds of object (ships, heroes, abilities, buildings), so the registry tracks each combination separately: **24,221 tag-on-object pairs**. The table gives both.

| | Tag names | Pairs |
|---|---:|---:|
| In the XML files | 3,187 | 24,221 |
| Used by our game somewhere (fully or partly) | 1,945 | 6,220 |
| Open, and checked: really missing | 1,067 | 2,801 |
| Open, but nobody has checked yet | 787 | 14,085 |
| Of the used pairs: consumer found for the same tag elsewhere, not reviewed | 40 | 157 |

Most open pairs have not been checked by anyone yet: the registry filled them in automatically from the XML files, so "open" mostly means "not checked", not "not working". A tag name counts as used when at least one of its pairs is used, and as open when at least one is open, so one name can be in several rows and the name column does not add up. The name is the last part of the tag path with letter case ignored (`Abilities/Absorb_Blaster_Ability/Absorb_Chance` is `Absorb_Chance`).

## What is used and what is not

The registry covers 24,221 class/tag pairs. It records 3,324 as applied and 2,896 as partly applied; 16,886 are open. Parsing a value alone does not count as using it.

Not needed: 488 foc-ignores, 12 by-design. Planned for later: 423 presentation-later, 75 deferred, 116 land-or-galactic, 1 multiplayer. Later labels describe postponed work, not proof that the game ignores those values.

By area:

- **ai**: 460 pairs; 71 applied, 85 partial, 272 open, 32 not needed or planned for later.
- **combat**: 9,395 pairs; 1,112 applied, 1,057 partial, 7,126 open, 100 not needed or planned for later.
- **data**: 2,442 pairs; 130 applied, 154 partial, 2,100 open, 58 not needed or planned for later.
- **economy**: 2,330 pairs; 522 applied, 475 partial, 1,212 open, 121 not needed or planned for later.
- **fighters**: 701 pairs; 20 applied, 126 partial, 518 open, 37 not needed or planned for later.
- **movement**: 1,752 pairs; 141 applied, 224 partial, 1,304 open, 83 not needed or planned for later.
- **presentation**: 7,141 pairs; 1,328 applied, 775 partial, 4,354 open, 684 not needed or planned for later.

The largest outstanding groups are:

- **combat / todo**: 5,725 pairs, including @SubObjectList, Abilities/@SubObjectList, Abilities/Absorb_Blaster_Ability/@Name (legacy EAWR-6215).
- **presentation / todo**: 3,324 pairs, including Absorb_Blaster_Ability/Owner_Light_Effect_Color, Absorb_Blaster_Ability/Owner_Light_Effect_Color2, Absorb_Blaster_Ability/Owner_Light_Effect_Duration (legacy EAWR-6215).
- **data / todo**: 2,075 pairs, including @Description, @Descrtiption, @Name (legacy EAWR-6215).
- **movement / todo**: 1,191 pairs, including Alternate_Max_Rate_Of_Turn, Alternate_Max_Speed, Autonomous_Move_Extension_Vs_Attacker (legacy EAWR-6215).
- **economy / todo**: 1,065 pairs, including Abilities/Galaxy_Wide_Upgrade_Ability/Land_Upgrade_Type, Abilities/Slicer_Ability/@Name, Activated_Slice_Ability_Names (legacy EAWR-6215).
- **combat / todo**: 746 pairs, including Abilities/@SubObjectList, Abilities/Absorb_Blaster_Ability/Absorb_Chance, Abilities/Absorb_Blaster_Ability/Activation_Style (legacy EAWR-3776).
- **fighters / todo**: 497 pairs, including Always_Spawn_In_Orbit, Battlefield_Modifier_Ability/Reinforcement_Time_Multiplier, Black_Market_Ability/Max_Respawn_Times (legacy EAWR-6215).
- **presentation / todo**: 497 pairs, including @Name, Abilities/@SubObjectList, Abilities/Combat_Bonus_Ability/@Name (legacy EAWR-3776).

Each area's tables below name the missing kinds, current consumers and tracking ticket. An applied claim remains subject to consumer review; these totals are not runtime coverage.

## Status legend

| Status | Meaning |
|---|---|
| applied | The value reaches our simulation or presentation; parsing alone does not count. |
| partial | Applied for the listed kinds, with missing kinds still to implement. |
| todo | A behaviour remains to implement; the ticket tracks the work. |
| presentation-later | Presentation work planned for later. |
| foc-ignores | The registry records evidence that FoC ignores this value. |
| deferred | Explicitly postponed; see the note or tracking ticket. |
| by-design | Our implementation intentionally replaces this mechanism; the evidence cites the rule that says so. |
| land-or-galactic | Land battle or galactic campaign work planned for later. |
| multiplayer | Multiplayer work planned for later. |

## Totals by status

| Status | Pairs |
|---|---:|
| applied | 3324 |
| &nbsp;&nbsp;applied: consumer found for the same tag elsewhere, not reviewed | 157 |
| partial | 2896 |
| todo | 16886 |
| &nbsp;&nbsp;todo: checked and missing | 2801 |
| &nbsp;&nbsp;todo: not checked yet | 14085 |
| presentation-later | 423 |
| foc-ignores | 488 |
| deferred | 75 |
| by-design | 12 |
| land-or-galactic | 116 |
| multiplayer | 1 |
| **Total** | **24221** |

## Totals by area

| Area | Tag names | Pairs | Open pairs | Open, not checked yet |
|---|---:|---:|---:|---:|
| [ai](ai.md) | 128 | 460 | 272 | 263 |
| [combat](combat.md) | 1323 | 9395 | 7126 | 5721 |
| [data](data.md) | 363 | 2442 | 2100 | 2075 |
| [economy](economy.md) | 675 | 2330 | 1212 | 1049 |
| [fighters](fighters.md) | 125 | 701 | 518 | 496 |
| [movement](movement.md) | 265 | 1752 | 1304 | 1191 |
| [presentation](presentation.md) | 1516 | 7141 | 4354 | 3290 |

Regenerate with `python tools/inventory/tag_report.py --batch`, then verify with `python tools/inventory/tag_report.py --check`. Do not edit generated pages by hand.
