# Modern auto-resolve: combat profiles (legacy EAWR-3148)

## Space

One profile per type that can fight in space, built from the unit tables a fought battle is built from
(`src/campaign/auto_resolve_profiles.cpp`). The modern campaign builds the profiles on its worker pool before collecting load notes.
A campaign that starts with the original rules prepares none of this and keeps no unit tables (legacy EAWR-14030); a switch during play
loads the tables again and builds on one background thread, and a modern battle that comes first waits for it. Leaving the campaign stops that thread at its next safe point.
Their load notes are then handed out once. The headless report compares every field and load note across worker counts.

| Profile value | Read from | Rule |
|---|---|---|
| Damage per second | Each weapon of the combat profile: damage divided by mean frames per pulse, with integer recharge draws, object jitter and a one-frame minimum per service | space-weapon-fire; WAD-03 (a projectile with no direct damage hits with its blast damage) |
| Range | The distance the weapon's shot travels | DG-23 |
| Target restriction | `Fire_Category_Restrictions`, vetoes every matching target bit. Ship restrictions also apply outside independent opportunity fire | space-weapon-fire |
| Hit share | `Fire_Inaccuracy_Distance` or the fixed radius, doubled, at full range, against the target class's half width; a homing shot always hits | DG-24 |
| Target half width | The mean over a class's types of `Select_Box_Scale` x `Scale_Factor` (the size its selection box is drawn at; the tables are loaded without models) times `half_width_share`, 0.25; a result under `minimum_half_width`, 2, is a placeholder and not counted (a mod's base ship type authors 1); a class with no counted type takes the mean of all. Calibration sets the share | DG-31 |
| Damage to armour and shields | The durability table's rules, one matrix, indexed by armour type or shield armour type | DG-06, DG-12 |
| Hull | The destroyable hardpoints of a type that dies with the last of them, else the hull; health multiplier included | HD-01, HD-02, HD-21 |
| Shields, recharge | Maximum shield, refresh per recharge, and the recharge interval | DG-13 |
| Carried craft | The hangar at each tech level: starting count, reserve (negative: unlimited) and launch delay | FL-02, FL-11, HD-13 |
| Squadron | The sum of its craft | |
| Hero bonuses | Enabled `Combat_Bonus_Ability` rows: tactical filters select recipients. Each stat takes the strongest nonzero value per stacking category, then sums categories. Health and shields affect separate pools. Defence reduces hits. Refresh stays unchanged | WHE-13, WHE-14, DG-26 |
| Class | The first `CategoryMask` name the enum holds; every name is a role | |
| Difficulty | Health, shield and damage multipliers of a computer player's side (a human side keeps one), through the function a campaign battle uses | WTA-46, WGT-128, HD-01 |
| Unlimited craft | An unlimited reserve is the largest count; an unlimited number alive at once counts as one that is always replaced | FL-02 |

The difficulty also changes credits, build times and how the AI plans. Auto-resolve buys and plans nothing, so those are
not part of a side's modifiers.

For missing hull, EAWR-LOAD-1260 identifies each estimate based on AI_Combat_Power and measured class totals.
Absent tactical definitions and rejected automatic weapons can receive estimated guns. A known unarmed body stays unarmed. Company and squadron
bonus sources remain available even when they cannot fight in space.

A-06 estimates bearing from broadside through forward to broadside. Ordinary mounts without bones use the
body axis. Required turrets need a frame and use its negative Y axis (WSW-18). Craft on directed attack runs
keep forward mounts on target. The report lists each mount's rate before and after bearing.
DG-05 uses the loaded curve at the mean eligible hit interval after every target role veto.
A type's speed is its `Max_Speed` per logical frame times the domain's `Object_Max_Speed_Multiplier_*` and the frame rate,
so the exchange's fleets close in game seconds.
The pair report shows expected residual countdown, projectile travel and the signed difference between the
first-contact curve endpoint and sustained fire. The exchange uses sustained rates. Approach, turning, energy gates, attrition
of individual mounts, blast neighbours and activated abilities remain approximations or omissions.

## Land (legacy EAWR-14111)

The land profiles are a set of their own with the same fields, built by the same code from a land load of the unit tables.
The modern solver reads them for every ground battle (legacy EAWR-14131). No value is calibrated.

They are prepared at the same moments as the space profiles: nothing with the original rules, at the end of a load or
restore with the modern ones, and on the background thread after a switch. Each side is published by itself, space first, so a
space battle right after a switch waits for the space side only. A headless caller that hands over no owner of the game files (the
calibration) cannot read them later: it loads the land side at the start, in a campaign with the original rules too.
The same build reads the land map of every planet of the campaign, one map per worker, and keeps
only its landing points and native units, so no battle and no forecast opens a map. Turrets on build pads come from the
campaign's own record of what was built. The types are picked on the workers. The land unit
tables are then read on a thread beside the space build, or after it when there is one thread, and the land build splits over the workers
like the space one. The load takes every company and
every other type with a land model from the galactic table
(scenery without health, weapon, garrison or strength left out), then what their spawn lists name, so types of a mod come in the
same way. A turret of a build pad and a unit that a map's spawner releases are in that table when they carry health, a weapon or
a strength of their own; one the table lacks is added from the build lists of the pads and the unit lists of the spawners. A type that
cannot be loaded is skipped with a note, and the others are measured without it. It reads no models. Its tables move into the profile source and are released once the profiles are built.

| Profile value | Read from | Rule |
|---|---|---|
| Company | `Company_Units`, one body per entry; a hero with `Unique_Ground_Unit` is that body; a member with `Stay_In_Transport_During_Ground_Battle` does not count | Sum of the members' weapons, health, shields and recharge, with the member count. LC-01, LC-43 |
| Other types | The type's own body: vehicles, air units and heroes without a company, turrets, buildings | A type with a weapon, a strength, a garrison, or health and a class. Classless scenery has none |
| Class, roles | The first body's `CategoryMask`, else the company's | Shots, restrictions and scatter meet the bodies |
| Hit share | An object weapon's `Targeting_Fire_Inaccuracy`, a mount's `Fire_Inaccuracy_Distance`, or the type's `Targeting_Fire_Inaccuracy_Fixed_Radius`, which replaces both | WLEN-19: used as authored, not doubled as in space, at full range, without weather, against the target class's half width. A homing shot always hits |
| Blast | `Projectile_Blast_Area_Range` of a shot without direct damage | It may land beside its target by `blast_share` of the radius |
| Target half width | The mean over a class's bodies of `Custom_Hard_XExtent` and `Custom_Hard_YExtent`, else `Custom_Soft_Footprint_Radius`, times `Scale_Factor` and `half_width_share`; a body without either takes `Select_Box_Scale` times `select_box_share` | |
| Arc | A body that moves turns to its target. A body that does not counts each weapon by its arc's part of the full circle | |
| Health | As in space, with the land health multiplier | HD-01, HD-21 |
| Speed | The team container's `Max_Speed` for a formation, else the slowest member | LC-06 |
| Garrison | `Starting_Spawned_Units_Tech_N`, `Reserve_Spawned_Units_Tech_N` and `Spawned_Squadron_Delay_Seconds` of a building with `SPAWN_SQUADRON`, in the fields a ship's hangar uses | WAR-77: a level without rows takes the nearest lower one, a type counts with its first row; a negative reserve is unlimited |

A type without usable data is estimated as in space and named in one EAWR-LOAD-1260 note. A company counts the members that
loaded with a health of their own, in its sums and in its member count alike. One note names each member left out. Only a company
of which no member loaded is estimated. A weapon the loader has to drop counts as missing data.

Left out: abilities and weapon modes, deployment (a unit's deployed and mobile guns both count), cover, terrain, weather,
crushing, base shields and base power, occupants of bunkers, bombing runs and bombardment, and the further victims of a blast.
