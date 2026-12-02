# XML tag coverage

Generated from [statuses.json](../statuses.json). For how coverage is assessed, see the
[registry guide](../../tag-coverage.md). These are registry claims, not a runtime test of every tag.

Below the summary, counts are **(object class, tag) pairs**, not unique tag names or JSON rows.
A row shared by three classes contributes three pairs. All scopes are counted together.

## Where we stand

The game's XML files use **3,174 different tag names**. A tag name such as `Max_Speed` appears on many kinds of object (ships, heroes, abilities, buildings), so the registry tracks each combination separately: **24,207 tag-on-object pairs**. The table gives both.

| | Tag names | Pairs |
|---|---:|---:|
| In the XML files | 3,174 | 24,207 |
| Used by our game somewhere (fully or partly) | 1,769 | 5,647 |
| Open, and checked: really missing | 1,153 | 3,073 |
| Open, but nobody has checked yet | 808 | 14,365 |
| Of the used pairs: consumer found for the same tag elsewhere, not reviewed | 41 | 158 |

Most open pairs have not been checked by anyone yet: the registry filled them in automatically from the XML files, so "open" mostly means "not checked", not "not working". A tag name counts as used when at least one of its pairs is used, and as open when at least one is open, so one name can be in several rows and the name column does not add up. The name is the last part of the tag path with letter case ignored (`Abilities/Absorb_Blaster_Ability/Absorb_Chance` is `Absorb_Chance`).

## What is used and what is not

The registry covers 24,207 class/tag pairs. It records 3,046 as applied and 2,601 as partly applied; 17,438 are open. Parsing a value alone does not count as using it.

Not needed: 481 foc-ignores, 11 by-design. Planned for later: 432 presentation-later, 75 deferred, 119 land-or-galactic, 4 multiplayer. Later labels describe postponed work, not proof that the game ignores those values.

By area:

- **ai**: 460 pairs; 71 applied, 82 partial, 275 open, 32 not needed or planned for later.
- **combat**: 9,395 pairs; 956 applied, 873 partial, 7,470 open, 96 not needed or planned for later.
- **data**: 2,442 pairs; 108 applied, 110 partial, 2,166 open, 58 not needed or planned for later.
- **economy**: 2,330 pairs; 508 applied, 472 partial, 1,226 open, 124 not needed or planned for later.
- **fighters**: 701 pairs; 19 applied, 118 partial, 527 open, 37 not needed or planned for later.
- **movement**: 1,752 pairs; 135 applied, 216 partial, 1,318 open, 83 not needed or planned for later.
- **presentation**: 7,127 pairs; 1,249 applied, 730 partial, 4,456 open, 692 not needed or planned for later.

The largest outstanding groups are:

- **combat / todo**: 5,807 pairs, including @SubObjectList, Abilities/@SubObjectList, Abilities/Absorb_Blaster_Ability/@Name (legacy EAWR-6215).
- **presentation / todo**: 3,421 pairs, including Absorb_Blaster_Ability/Owner_Light_Effect_Color, Absorb_Blaster_Ability/Owner_Light_Effect_Color2, Absorb_Blaster_Ability/Owner_Light_Effect_Duration (legacy EAWR-6215).
- **data / todo**: 2,166 pairs, including @Description, @Descrtiption, @Name (legacy EAWR-6215).
- **movement / todo**: 1,192 pairs, including Alternate_Max_Rate_Of_Turn, Alternate_Max_Speed, Autonomous_Move_Extension_Vs_Attacker (legacy EAWR-6215).
- **economy / todo**: 1,055 pairs, including Additional_Population_Capacity, Affiliation, Always_Instantiate_Galactic (legacy EAWR-6215).
- **combat / todo**: 937 pairs, including Abilities/@SubObjectList, Abilities/Absorb_Blaster_Ability/Absorb_Chance, Abilities/Absorb_Blaster_Ability/Activation_Style (legacy EAWR-3776).
- **presentation / todo**: 517 pairs, including @Name, Abilities/@SubObjectList, Abilities/Combat_Bonus_Ability/@Name (legacy EAWR-3776).
- **fighters / todo**: 502 pairs, including Always_Spawn_In_Orbit, Battlefield_Modifier_Ability/Reinforcement_Time_Multiplier, Black_Market_Ability/Max_Respawn_Times (legacy EAWR-6215).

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
| applied | 3046 |
| &nbsp;&nbsp;applied: consumer found for the same tag elsewhere, not reviewed | 158 |
| partial | 2601 |
| todo | 17438 |
| &nbsp;&nbsp;todo: checked and missing | 3073 |
| &nbsp;&nbsp;todo: not checked yet | 14365 |
| presentation-later | 432 |
| foc-ignores | 481 |
| deferred | 75 |
| by-design | 11 |
| land-or-galactic | 119 |
| multiplayer | 4 |
| **Total** | **24207** |

## Totals by area

| Area | Tag names | Pairs | Open pairs | Open, not checked yet |
|---|---:|---:|---:|---:|
| [ai](ai.md) | 128 | 460 | 275 | 266 |
| [combat](combat.md) | 1323 | 9395 | 7470 | 5801 |
| [data](data.md) | 363 | 2442 | 2166 | 2166 |
| [economy](economy.md) | 675 | 2330 | 1226 | 1055 |
| [fighters](fighters.md) | 125 | 701 | 527 | 502 |
| [movement](movement.md) | 265 | 1752 | 1318 | 1192 |
| [presentation](presentation.md) | 1503 | 7127 | 4456 | 3383 |

Regenerate with `python tools/inventory/tag_report.py --batch`, then verify with `python tools/inventory/tag_report.py --check`. Do not edit generated pages by hand.
