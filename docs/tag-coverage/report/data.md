# data tag coverage

[All areas and legend](README.md)

| Status | Pairs |
|---|---:|
| applied | 155 |
| &nbsp;&nbsp;applied: consumer found for the same tag elsewhere, not reviewed | 23 |
| partial | 154 |
| todo | 2075 |
| &nbsp;&nbsp;todo: checked and missing | 3 |
| &nbsp;&nbsp;todo: not checked yet | 2072 |
| presentation-later | 0 |
| foc-ignores | 58 |
| deferred | 0 |
| by-design | 0 |
| land-or-galactic | 0 |
| multiplayer | 0 |
| **Total** | **2442** |

Tables group the exact object class families listed together in the registry. Object kinds
are station, ship, squadron or craft when specified; an empty kind list means the whole
listed class. Each consumer retains its own kinds and rule IDs. Rule IDs are plain text:
the registry does not supply public link targets. Tickets refer to the private tracker
and are plain numbers. Code locations are repository paths without identifier anchors.

## Abilities

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Absorb_Blaster_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Absorb_Blaster_Ability/Absorb_Chance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Absorb_Blaster_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Absorb_Blaster_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Absorb_Blaster_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Arc_Sweep_Attack_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Battlefield_Modifier_Ability/@Name | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WGT-50 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Battlefield_Modifier_Ability/Activation_Style | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WGT-50 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Battlefield_Modifier_Ability/Apply_To_All_Allies | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WGT-50 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Battlefield_Modifier_Ability/Enable_Bombing_Runs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Battlefield_Modifier_Ability/Initially_Enabled | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WGT-50 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Battlefield_Modifier_Ability/Reverse_Application_Logic | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Battlefield_Modifier_Ability/Stacking_Category | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WGT-50 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Battlefield_Modifier_Ability/Stealth_Duration_Multiplier | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Black_Market_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Black_Market_Ability/Initially_Enabled | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Black_Market_Ability/Price_Modifier | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Combat_Bonus_Ability/@Name | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WHE-53 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Combat_Bonus_Ability/Activation_Style | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WHE-53 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Combat_Bonus_Ability/Applicable_Unit_Categories | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WHE-53 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Combat_Bonus_Ability/Applicable_Unit_Types | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WHE-53 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Combat_Bonus_Ability/Defense_Bonus_Percentage | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WHE-53 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Combat_Bonus_Ability/Fire_Range_Bonus_Percentage | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WHE-53 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Combat_Bonus_Ability/Stacking_Category | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WHE-53 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Combat_Bonus_Ability/Unit_Strength_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Corruption_Ability/@Name | applied | corruption ability profile (src/campaign/live_setup.cpp) | WGCH-01, WGCH-03 | 6909 | src/campaign/live_setup.cpp | The live ability setup reads both authored forms of the corruption action (Corruption_Ability and the older Corrupt_Planet_Ability) and binds the one the game constants route by name.; GCA-01; basis: reviewed |
| Drain_Life_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Charging_Time_In_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Drain_Effect_Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Drain_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Duration_In_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Max_Drain_Victims | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Should_Heal | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Earthquake_Attack_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Eat_Attack_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Enable_Radar_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Enhance_Defense_Ability/@Name | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WGT-50 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Enhance_Defense_Ability/Activation_Style | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WGT-50 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Enhance_Defense_Ability/Apply_To_All_Allies | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WGT-50 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Enhance_Defense_Ability/Enhancement_Percentage | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WGT-50 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Enhance_Defense_Ability/Stacking_Category | partial | live automatic land command sources (src/skirmish/economy.cpp); missing: Other activation styles or scene types outside the admitted profiles. | WGT-50 | 6215 | src/skirmish/economy.cpp | Standalone land uses authored automatic command profiles and the source ledger.; basis: reviewed |
| Enhance_Defense_Ability/Unit_Strength_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Find_Weakness_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Find_Weakness_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Find_Weakness_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Find_Weakness_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Find_Weakness_Ability/Initially_Enabled | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Find_Weakness_Ability/Stacking_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Healing_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Galactic_Sabotage_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Galactic_Stealth_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Generic_Attack_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Hero_Protection_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Hero_Protection_Ability/Stacking_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Income_Stream_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Income_Stream_Mod_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Neutralize_Hero_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Neutralize_Hero_Ability/Can_Neutralize_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Neutralize_Hero_Ability/Can_Neutralize_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Permanent_Weapon_Swap_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Planet_Destruction_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Political_Control_Protection_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Political_Transition_Bonus_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Redirect_Blaster_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Redirect_Blaster_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Redirect_Blaster_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Redirect_Blaster_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Redirect_Blaster_Ability/Block_Chance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Redirect_Blaster_Ability/Initially_Enabled | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Redirect_Blaster_Ability/Reaction_Arc_In_Degrees | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Redirect_Blaster_Ability/Redirect_Chance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reduce_Production_Price_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Remove_Corruption_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Retreat_Prevention_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sensor_Jamming_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sensor_Jamming_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sensor_Jamming_Ability/Duration_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Siphon_Credits_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Slicer_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Slicer_Ability/Chance_Affinity_Modifier | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Slicer_Ability/Chance_Modifier_By_Base_Level | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Spawn_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| System_Spy_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| System_Spy_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| System_Spy_Ability/Duration_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| System_Spy_Ability/Initially_Enabled | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| System_Spy_Ability/See_Base_Levels | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| System_Spy_Ability/See_Fleet_Contents | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| System_Spy_Ability/See_Force_Sensitive_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| System_Spy_Ability/See_Major_Stealth_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| System_Spy_Ability/See_Minor_Stealth_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| System_Spy_Ability/See_Most_Powerful_Ship | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| System_Spy_Ability/See_Num_Fleets | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| System_Spy_Ability/See_Num_Ground_Companies | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| System_Spy_Ability/See_Special_Structures | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Action

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Action_Object | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Action_Relevance_Constant | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Action_Relevance_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## AIGoalProposalFunction

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Function | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## AIGoalType

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Activation_Tracking_Duration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| GameMode | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Global_Exclusions | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Like | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Per_Activation_Failure_Desire_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Per_Failure_Desire_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reachability | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Time_Limit | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Tracking_Duration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## AIPersonalityData

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Aggressiveness | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Focus | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Assistance_Unit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CanCellStack | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Converted_To_Enemy_Die_Time_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Good_Against | applied | whole class (src/presentation/ui/hud_shell.cpp) | none recorded | 6215 | src/presentation/ui/hud_shell.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Vulnerable_To | applied | whole class (src/presentation/ui/hud_shell.cpp) | none recorded | 6215 | src/presentation/ui/hud_shell.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Combustible | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| MaxJiggleDistance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Ranking_In_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Walk_Transition | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## AssistanceCompany

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Encyclopedia_Good_Against | applied | whole class (src/presentation/ui/hud_shell.cpp) | none recorded | 6215 | src/presentation/ui/hud_shell.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Vulnerable_To | applied | whole class (src/presentation/ui/hud_shell.cpp) | none recorded | 6215 | src/presentation/ui/hud_shell.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Homogeneous | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## AudioConstants

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Default_MSS_DIG_DS_FRAGMENT_CNT | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Default_MSS_DIG_DS_MIX_FRAGMENT_CNT | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| MSS_3D_Provider_Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sustained_IO_MSS_DIG_DS_FRAGMENT_CNT | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sustained_IO_MSS_DIG_DS_MIX_FRAGMENT_CNT | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## BlackMarketItem

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ability_Names | partial | campaign space tactical abilities (src/sim/tactical/abilities.cpp); missing: land and other unqualified consumers | WGEP-145 | 6241 | src/sim/tactical/abilities.cpp | WGEP-145: campaign space uses the authored market identity and owner purchase state; other domains remain open.; basis: auto |
| Localized_Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Localized_Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Uncommon_Price_Multiplier | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Used_By_Units | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## BlackMarketItems

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Item/@Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Campaign

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Era_Start | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Human_Victory_Cycle_Limit | applied | whole class (src/campaign/setup.cpp); whole class (src/data/galactic/galactic_campaigns.cpp) | WGS-15, WGS-16; WGS-15, WGS-16 | — | src/campaign/setup.cpp; src/data/galactic/galactic_campaigns.cpp | Installed on the human or AI victory conditions by plan_victory_setup and evaluated by the victory predicates; tests/galactic/campaign_setup_tests.cpp victory_parameter_tags.; basis: reviewed |
| Human_Victory_Leader_Names | applied | whole class (src/campaign/setup.cpp); whole class (src/data/galactic/galactic_campaigns.cpp) | WGS-15, WGS-16; WGS-15, WGS-16 | — | src/campaign/setup.cpp; src/data/galactic/galactic_campaigns.cpp | Installed on the human or AI victory conditions by plan_victory_setup and evaluated by the victory predicates; tests/galactic/campaign_setup_tests.cpp victory_parameter_tags.; basis: reviewed |
| Use_Default_Forces | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Campaign, Planet, TradeRoute

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | applied | whole class (src/data/xml_registry.cpp) | R-08, R-11 | — | src/data/xml_registry.cpp | basis: reviewed |

## CaptureableShip

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## CIN_GroundInfantry, Cin_GroundProp, Cin_GroundStructure, Cin_GroundVehicle, Cin_Projectile, CIN_SpaceProp, CIN_SpaceUnit, Cin_TransportUnit, CommandBarComponent, Container, Decal, Difficulty_Adjustment, Faction, GenericHeroUnit, GroundBase, GroundBuildable, GroundCompany, GroundInfantry, GroundStructure, GroundVehicle, HardPoint, Hero_Clash, HeroCompany, HeroUnit, Indigenous_Unit, LandBombingUnit, LandPrimarySkydome, LandSecondarySkydome, LightSource, Marker, MiscObject, Mobile_Defense_Unit, MOV_Cinematic, Movie, MultiplayerStructureMarker, MusicEvent, Particle, Priority_Set, Projectile, Prop_Desert, Prop_Felucia, Prop_Forest, Props_Generic, Props_Snow, Props_Story, Props_Swamp, Props_Temperate, Props_Urban, Props_Volcanic, ScriptMarker, SecondaryStructure, SFXEvent, Slave_Unit, SlaveCompany, SpaceBuildable, SpacePrimarySkydome, SpaceProp, SpaceSecondarySkydome, SpaceStructure, SpaceUnit, SpecialEffect, SpecialStructure, SpeechEvent, Squadron, StarBase, TacticalCamera, TechBuilding, TradeRouteLine, TransportUnit, UniqueUnit, UpgradeObject

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | applied | whole class (src/data/xml_registry.cpp) | R-08, R-11 | — | src/data/xml_registry.cpp | basis: reviewed |

## Cin_GroundProp

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## CIN_SpaceUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Encyclopedia_Good_Against | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Vulnerable_To | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ranking_In_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## Combat_Bonus_Ability

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## CommandBarComponent

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Container

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Harass_Enemy_Exclusion_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Generic_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/GUI_Activated_Ability_Name/@Editor_Ignore | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Corvette

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## DatabaseMapExport

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| KeyMapToClassDefinitions/KeyMapTable/@ElementCount | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| KeyMapToClassDefinitions/KeyMapTable/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| KeyMapToClassDefinitions/KeyMapTable/Parameter | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| KeyMapToClassDefinitions/KeyMapTable/Parameter/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| KeyMapToClassDefinitions/KeyMapTable/Parameter/@Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## DCUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| IsDeathClone | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Presence_Range | applied | whole class (apps/viewer/src/live_session_presence.cpp); whole class (src/presentation/animation/land_presence.cpp) | WLAN-15, WLAN-19; WLAN-15 | — | apps/viewer/src/live_session_presence.cpp; src/presentation/animation/land_presence.cpp | WLAN-15: an IMPOSING_PRESENCE source reaches the reacting units inside the box of half-width Presence_Range; the land viewer services it (WLAN-19).; basis: reviewed |
| Ship_Class | applied | whole class (apps/viewer/src/world_ui_prepare.cpp) | none recorded | 6215 | apps/viewer/src/world_ui_prepare.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Death_Clone

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Bombing_Run_Prevention_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| IsDeathClone | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Presence_Range | applied | whole class (apps/viewer/src/live_session_presence.cpp); whole class (src/presentation/animation/land_presence.cpp) | WLAN-15, WLAN-19; WLAN-15 | — | apps/viewer/src/live_session_presence.cpp; src/presentation/animation/land_presence.cpp | WLAN-15: an IMPOSING_PRESENCE source reaches the reacting units inside the box of half-width Presence_Range; the land viewer services it (WLAN-19).; basis: reviewed |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Deathclone

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## Debug_Dummy

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Debug_Objects

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| DebugUnit/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| DebugUnit/Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| DebugUnit/Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| DebugUnit/Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| DebugUnit/CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| DebugUnit/Combat_Power_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| DebugUnit/Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| DebugUnit/Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| DebugUnit/Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| DebugUnit/Is_Generic_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| DebugUnit/Is_Sprite | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| DebugUnit/Ranking_In_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| DebugUnit/Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| DebugUnit/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| DebugUnit/Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Draw3DTextCrawl

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Has_Header | applied | whole class (apps/viewer/src/text_crawl.cpp) | TCR-03 | — | apps/viewer/src/text_crawl.cpp | basis: reviewed |
| Polygon_Tex_Param_Name | applied | whole class (apps/viewer/src/text_crawl.cpp) | TCR-03 | — | apps/viewer/src/text_crawl.cpp | basis: reviewed |

## Dummy

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 1450 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| CategoryMask | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Space_Evaluator | partial | ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); new ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); admitted ordinary live space body evaluator metadata (src/skirmish/ai.cpp); missing: deployment of this definition into the live space view when it is map-only, abstract or carried | GS-10, SG-AI-01; GS-10, SG-AI-01; GS-10, SG-AI-01 | 6215 | src/script/foc/tactical_ai_world.hpp; src/skirmish/ai.cpp | The shared effective flag reader, AI type adapter and goal-target providers do not look at the XML element label (SG-CLS-01/02), so a dummy body that is already admitted to the live space view is covered (SG-AI-01). Whether this definition is admitted at all is a separate qualification; an authored flag alone does not deploy it. Owning lane: SK.; basis: reviewed |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Ranking_In_Category | partial | selected live physical ship or craft speakers (apps/viewer/src/battle_audio_events.cpp); resolved loaded space voice types (apps/viewer/src/battle_audio_prepare.cpp); category-admitted space command speakers (src/presentation/audio/sfx.cpp); missing: galactic portrait, stack and hero ordering consumers outside this voice audit, land consumers, logical squadron-root ranking (BA-24 resolves the leading live craft), map-only or other objects outside the loaded physical speaker closure | BA-20, BA-24; BA-20; BA-20 | 4532 | apps/viewer/src/battle_audio_events.cpp; apps/viewer/src/battle_audio_prepare.cpp; src/presentation/audio/sfx.cpp | The shared audio preparation reads resolved type ranking without an element-label gate; BA-20 consumes it for a live category-admitted physical speaker. BA-24 uses the squadron leader craft, so this audit does not claim root-container ranking or galactic ordering.; basis: reviewed |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Size_Value | foc-ignores | application not recorded | — | — | — | The debug build parses this object-type field, initializes it and copies it, but has no gameplay reader; no space-skirmish eligibility or size rule is driven by it (WPR-81).; WPR-81; basis: reviewed |
| SpaceBehavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 4532 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## DummyStructure

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 1450 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Destruction_Survivors | applied | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp) | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08, DS-11 | — | src/sim/tactical/session_destruction_survivors.cpp | docs/behaviour/destruction-survivors.md DS-11: read for every space body, whatever its class; the rules name no class condition, not checked class by class against the original.; basis: reviewed |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Fires_Forward | partial | loaded space object weapons (src/sim/tactical/combat_fire.cpp); resolved loaded space types (src/units/unit_tables_profiles.cpp); missing: unadmitted and metadata-only types; land and galactic consumers | OW-04, RFL-15, W-09; OW-01, OW-04 | 7652 | src/sim/tactical/combat_fire.cpp; src/units/unit_tables_profiles.cpp | Selected loaded space object weapons retain the resolved flag and use facing-only creation under OW-04, skipping target-point, lead, scatter and cone work. Inheritance alone does not deploy a template, transport or dummy object; land and galactic consumers remain separate.; basis: reviewed |
| Has_Space_Evaluator | partial | ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); new ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); admitted ordinary live space body evaluator metadata (src/skirmish/ai.cpp); missing: deployment of this definition into the live space view when it is map-only, abstract or carried | GS-10, SG-AI-01; GS-10, SG-AI-01; GS-10, SG-AI-01 | 6215 | src/script/foc/tactical_ai_world.hpp; src/skirmish/ai.cpp | The shared effective flag reader, AI type adapter and goal-target providers do not look at the XML element label (SG-CLS-01/02), so a dummy structure body that is already admitted to the live space view is covered (SG-AI-01). Whether this definition is admitted at all is a separate qualification; an authored flag alone does not deploy it. Owning lane: SK.; basis: reviewed |
| Is_Dummy | partial | ordinary otherwise eligible space freestore objects; special weapons are exempt (src/script/foc/ai_engine.cpp); eligible loaded space current types (src/units/unit_tables_decode.cpp); resolved runtime squadron team containers (src/units/unit_tables_profiles.cpp); missing: land freestore admission, objects and behavior shapes outside the loaded space type closure | DCL-01; DCL-01; DCL-01 | 650 | src/script/foc/ai_engine.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | DCL-01: current-type Is_Dummy excludes ordinary otherwise eligible space freestore objects, with the independent SPECIAL_WEAPON exemption. Logical purchases use their runtime container metadata. This does not implement arbitrary class/behavior admission or a render/creation gate.; basis: reviewed |
| Is_Named_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Sellable | applied | whole class (src/campaign/setup.cpp) | none recorded | — | src/campaign/setup.cpp | Sale permission at galactic production setup (GHUD-S84): Sellable_Never refuses, Sellable_Always overrides the hero and super weapon default. No numbered rule names the tag.; basis: reviewed |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Maximum_Destruction_Survivor_Count | applied | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp) | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08, DS-11 | — | src/sim/tactical/session_destruction_survivors.cpp | docs/behaviour/destruction-survivors.md DS-11: read for every space body, whatever its class; the rules name no class condition, not checked class by class against the original.; basis: reviewed |
| Minimum_Destruction_Survivor_Count | applied | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp) | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08, DS-11 | — | src/sim/tactical/session_destruction_survivors.cpp | docs/behaviour/destruction-survivors.md DS-11: read for every space body, whatever its class; the rules name no class condition, not checked class by class against the original.; basis: reviewed |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Ranking_In_Category | partial | selected live physical ship or craft speakers (apps/viewer/src/battle_audio_events.cpp); resolved loaded space voice types (apps/viewer/src/battle_audio_prepare.cpp); category-admitted space command speakers (src/presentation/audio/sfx.cpp); missing: galactic portrait, stack and hero ordering consumers outside this voice audit, land consumers, logical squadron-root ranking (BA-24 resolves the leading live craft), map-only or other objects outside the loaded physical speaker closure | BA-20, BA-24; BA-20; BA-20 | 4532 | apps/viewer/src/battle_audio_events.cpp; apps/viewer/src/battle_audio_prepare.cpp; src/presentation/audio/sfx.cpp | The shared audio preparation reads resolved type ranking without an element-label gate; BA-20 consumes it for a live category-admitted physical speaker. BA-24 uses the squadron leader craft, so this audit does not claim root-container ranking or galactic ordering.; basis: reviewed |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Size_Value | foc-ignores | application not recorded | — | — | — | The debug build parses this object-type field, initializes it and copies it, but has no gameplay reader; no space-skirmish eligibility or size rule is driven by it (WPR-81).; WPR-81; basis: reviewed |
| SpaceBehavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 4532 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| TSW_Post_Destruction_Wait_Frames | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| TSW_Power_Up_Countdown_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## EventMarker

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## FlagshipTemplate

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Destruction_Survivors | applied | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp) | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08, DS-11 | — | src/sim/tactical/session_destruction_survivors.cpp | docs/behaviour/destruction-survivors.md DS-11: read for every space body, whatever its class; the rules name no class condition, not checked class by class against the original.; basis: reviewed |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## FlagshipUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## FlagshipUnit, Freighter, SkirmishSpaceUnit, SpaceBuildable, SpecialStructure, TransportUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Lua_Script | partial | space objects with their own body (src/script/foc/tactical_ai.cpp); missing: land bodies and structures, script calls the host does not bind | SOS-01, SOS-40, SOS-44 | 652 | src/script/foc/tactical_ai.cpp | The space loader reads the script of every non-squadron object whatever its element is called, and the host attaches any named script except on decorations and types with a native substitute (SOS-44).; basis: reviewed |

## FlareType

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Diffuse | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Fraction | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Num_Slots | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Slot_X | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Slot_Y | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Freighter

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 1450 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Destruction_Survivors | applied | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp) | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08, DS-11 | — | src/sim/tactical/session_destruction_survivors.cpp | docs/behaviour/destruction-survivors.md DS-11: read for every space body, whatever its class; the rules name no class condition, not checked class by class against the original.; basis: reviewed |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Maximum_Destruction_Survivor_Count | applied | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp) | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08, DS-11 | — | src/sim/tactical/session_destruction_survivors.cpp | docs/behaviour/destruction-survivors.md DS-11: read for every space body, whatever its class; the rules name no class condition, not checked class by class against the original.; basis: reviewed |
| Minimum_Destruction_Survivor_Count | applied | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp) | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08, DS-11 | — | src/sim/tactical/session_destruction_survivors.cpp | docs/behaviour/destruction-survivors.md DS-11: read for every space body, whatever its class; the rules name no class condition, not checked class by class against the original.; basis: reviewed |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| SpaceBehavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 4532 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## Freighter, SpaceHero, SpaceUnit, SpecialStructure, TransportUnit, UniqueUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Is_Generic_Hero | partial | craft, ship, station (src/presentation/ui/world_ui.cpp); ship (src/skirmish/economy.cpp); craft, ship, station (src/units/unit_tables_profiles.cpp); missing: galactic consumers of these classes, hero gameplay consumers outside the bars and the hero tray | WSU-50; WHE-01, WHE-49; WSU-50 | 650 | src/presentation/ui/world_ui.cpp; src/skirmish/economy.cpp; src/units/unit_tables_profiles.cpp | The space loader reads the flag whatever the element is called; it admits the bars on its own (WSU-50).; basis: reviewed |

## GameConstants

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Object_Importance_Decay_Factor | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Overrun_Auto_Resolve_Multiple | applied | whole class (src/campaign/auto_resolve_live.cpp) | WAR-04, WAR-05, WAR-50, WAR-69, WGM-45, WGM-93 | — | src/campaign/auto_resolve_live.cpp | Admission reads the WAR-05 powers and weaker-side hero blocks only for a nonzero multiple in single player; the overrun loser retreats every round and the result screen is skipped. Omitted: EAR-61 zero.; debug build EAR-35, EAR-36, EAR-61, GUV-13: single-player arbitration compares weaker power x multiple with stronger power (strict); stock comments the entry out and the code default 0.0 disables it (docs/behaviour/walks/gc-autoresolve.md WAR-04, WAR-05; gc-movement-control.md WGM-45, WGM-93); basis: reviewed |
| Stealth_Detection_Time | applied | whole class (include/eawr/sim/tactical/abilities.hpp); whole class (src/units/unit_abilities.cpp) | WST-09; SKP-12, WST-09 | — | include/eawr/sim/tactical/abilities.hpp; src/units/unit_abilities.cpp | src/units/unit_support.cpp validates the optional seconds; unit_abilities.cpp binds trunc(seconds x 30) to the ability profile; stealth_invisible uses that hold (absent = 30 frames, the debug-build 1.0 s default). Stock data does not author it.; debug build EST-09; basis: reviewed |
| Unit_Presence_Relaxation_Time | applied | whole class (apps/viewer/src/live_session_presence.cpp); whole class (apps/viewer/src/presentation_constants.hpp) | WLAN-15, WLAN-19; WLAN-15 | — | apps/viewer/src/live_session_presence.cpp; apps/viewer/src/presentation_constants.hpp | WLAN-15: a presence record lasts this many seconds as logical frames, truncated; the land viewer reads it from GameConstants.; basis: reviewed |

## GameObjectType

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Abilities | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Bombing_Run_Percent_Modifier | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Create_Additional_Object | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Idle_Flinch_Interval_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Importance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Induced_Flinch_Intensity | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Induced_Flinch_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Keep_Moving_In_Battle | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Max_Flinch_Blend_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Max_Flinch_Hold_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Modifies_Bombing_Run_Time | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stopping_Distance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## GC_Dummy

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Generic_Structure

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Contain_Heroes_During_Ground_Battle | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Has_Space_Evaluator | partial | ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); new ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); admitted ordinary live space body evaluator metadata (src/skirmish/ai.cpp); missing: deployment of this definition into the live space view when it is map-only, abstract or carried | GS-10, SG-AI-01; GS-10, SG-AI-01; GS-10, SG-AI-01 | 6215 | src/script/foc/tactical_ai_world.hpp; src/skirmish/ai.cpp | The shared effective flag reader, AI type adapter and goal-target providers do not look at the XML element label (SG-CLS-01/02), so a generic structure body that is already admitted to the live space view is covered (SG-AI-01). Whether this definition is admitted at all is a separate qualification; an authored flag alone does not deploy it. Owning lane: SK.; basis: reviewed |
| Is_Community_Property | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Dummy | partial | ordinary otherwise eligible space freestore objects; special weapons are exempt (src/script/foc/ai_engine.cpp); eligible loaded space current types (src/units/unit_tables_decode.cpp); resolved runtime squadron team containers (src/units/unit_tables_profiles.cpp); missing: land freestore admission, objects and behavior shapes outside the loaded space type closure | DCL-01; DCL-01; DCL-01 | 650 | src/script/foc/ai_engine.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | DCL-01: current-type Is_Dummy excludes ordinary otherwise eligible space freestore objects, with the independent SPECIAL_WEAPON exemption. Logical purchases use their runtime container metadata. This does not implement arbitrary class/behavior admission or a render/creation gate.; basis: reviewed |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Place_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Place_Other_Type_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Size_Value | foc-ignores | application not recorded | — | — | — | The debug build parses this object-type field, initializes it and copies it, but has no gameplay reader; no space-skirmish eligibility or size rule is driven by it (WPR-81).; WPR-81; basis: reviewed |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## GenericHeroUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Absorb_Blaster_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Absorb_Blaster_Ability/Absorb_Chance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Absorb_Blaster_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Absorb_Blaster_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Absorb_Blaster_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Absorb_Blaster_Ability/Initially_Enabled | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Converted_To_Enemy_Die_Time_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Destruction_Survivors | partial | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp); missing: land GenericHeroUnit | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08, DS-11 | 6215 | src/sim/tactical/session_destruction_survivors.cpp | docs/behaviour/destruction-survivors.md DS-11: read for every space body, whatever its class; the rules name no class condition, not checked class by class against the original.; basis: reviewed |
| Fire_Category_Restrictions | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Holster_Disable_Engine_Loops | applied | whole class (apps/viewer/src/battle_audio_events.cpp); whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-25; WLAN-20; WLAN-23, WLAN-25 | — | apps/viewer/src/battle_audio_events.cpp; src/presentation/animation/land_holster.cpp | WLAN-23, WLAN-25: a holster stops the engine loops and the end of a draw lets them play again.; basis: reviewed |
| Holster_Minimum_Drawn_Time_In_Secs | applied | whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-20; WLAN-21, WLAN-22 | — | src/presentation/animation/land_holster.cpp | WLAN-22: a drawn weapon stays out this long after the last decision frame the unit fought.; basis: reviewed |
| Holster_Transition_Time_In_Secs | applied | whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-20; WLAN-21, WLAN-23 | — | src/presentation/animation/land_holster.cpp | WLAN-21, WLAN-23: the length of a draw or holster in logical frames, rounded.; basis: reviewed |
| Is_Force_Sensitive | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Named_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Sellable | applied | whole class (src/campaign/setup.cpp) | none recorded | — | src/campaign/setup.cpp | Sale permission at galactic production setup (GHUD-S84): Sellable_Never refuses, Sellable_Always overrides the hero and super weapon default. No numbered rule names the tag.; basis: reviewed |
| Is_Stationary_When_Attacking | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Moniker | foc-ignores | application not recorded | — | — | — | SG-CLS-04: no original object-definition handler or game tag consumer exists for this authored legacy name; fresh table/string/symbol checks are negative. This is not an alias for a similarly named supported behavior or field.; DCL-LEGACY; basis: reviewed |
| Presence_Range | applied | whole class (apps/viewer/src/live_session_presence.cpp); whole class (src/presentation/animation/land_presence.cpp) | WLAN-15, WLAN-19; WLAN-15 | — | apps/viewer/src/live_session_presence.cpp; src/presentation/animation/land_presence.cpp | WLAN-15: an IMPOSING_PRESENCE source reaches the reacting units inside the box of half-width Presence_Range; the land viewer services it (WLAN-19).; basis: reviewed |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stealth_Capable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unique_Space_Unit | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## GraphicDetailHardwareProfile

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| DefaultGraphicDetailLevel | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| DeviceIDListHEX | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| FillRateMpsPS13 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| FillRateMpsPS14 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| FillRateMpsPS20 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| GraphicDetailSettingName | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| VendorIDHEX | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| VertexRateMvsVS11 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## GraphicDetailSetting

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| EnvironmentDetail | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## GraphicDetailSettings

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| EOF/Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Ground_Structure_Goauld

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Base_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Can_Contain_Heroes_During_Ground_Battle | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Place_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Place_Other_Type_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Ground_Structure_Indigenous

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Ground_Structure_Neutral

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Base_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Fine_Tune_Occupied_Passability | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Include_In_UI_Map_Header | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Community_Property | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Secondary_Objective | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Ground_Structure_Other

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Bombing_Run_Prevention_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Can_Contain_Heroes_During_Ground_Battle | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Community_Property | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Place_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Place_Other_Type_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| SpaceAutoResolveHitRate | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| SpaceAutoResolveStunRate | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Ground_Structure_Tauri

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Base_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Disable_Force_Abilities_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Place_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Place_Other_Type_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Ground_Structure_Unused

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Base_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Bombing_Run_Prevention_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Can_Contain_Heroes_During_Ground_Battle | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Fine_Tune_Occupied_Passability | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Community_Property | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Sprite | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Requires_Base_Power | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Secondary_Objective | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Ground_Structure_Wraith

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Base_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Bombing_Run_Prevention_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Can_Contain_Heroes_During_Ground_Battle | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Place_Other_Type_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## GroundBuildable

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Destroy_When_Child_Dies | applied | land build pads (src/skirmish/economy.cpp); land build pads (src/units/unit_tables_land.cpp) | LC-92, WBP-27; LC-92, WBP-27 | — | src/skirmish/economy.cpp; src/units/unit_tables_land.cpp | basis: reviewed |
| Encyclopedia_Good_Against | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Vulnerable_To | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## GroundCompany

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| @Descrtiption | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Available_In_Skirmish | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Can_Be_Only_One | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Combat_Power_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Force_Sensitive | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Generic_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Named_Hero | applied | build-list load fixup types (src/units/galactic_types.cpp) | WGEP-158 | — | src/units/galactic_types.cpp | basis: reviewed |
| Is_Sellable | applied | whole class (src/campaign/setup.cpp) | none recorded | — | src/campaign/setup.cpp | Sale permission at galactic production setup (GHUD-S84): Sellable_Never refuses, Sellable_Always overrides the hero and super weapon default. No numbered rule names the tag.; basis: reviewed |
| LandBehavior | partial | selectable land team fallback (apps/viewer/src/battle_audio_events.cpp); missing: unselectable containers and other company behaviors | BA-L-02 | 10870 | apps/viewer/src/battle_audio_events.cpp | A selectable container can supply a missing leader line. An explicit team type takes precedence over the purchase definition.; basis: reviewed |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| MaxJiggleDistance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Ranking_In_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Reduce_Production_Time_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Radioactive_Contaminate_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## GroundInfantry

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Converted_To_Enemy_Die_Time_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Execute_Script_On_Type | partial | galactic AI hero scoring (src/campaign/ai_selection_content.cpp); tactical AI hero candidates (src/units/unit_tables_land.cpp); missing: running the type script's own answers | WGA-489; HA-03, SOS-34 | 6215 | src/campaign/ai_selection_content.cpp; src/units/unit_tables_land.cpp | Gates the script of the type itself (SOS-34, WGA-489); the object attachment of Lua_Script does not read it.; basis: reviewed |
| Fire_Category_Restriction | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Holster_Disable_Engine_Loops | applied | whole class (apps/viewer/src/battle_audio_events.cpp); whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-25; WLAN-20; WLAN-23, WLAN-25 | — | apps/viewer/src/battle_audio_events.cpp; src/presentation/animation/land_holster.cpp | WLAN-23, WLAN-25: a holster stops the engine loops and the end of a draw lets them play again.; basis: reviewed |
| Holster_Minimum_Drawn_Time_In_Secs | applied | whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-20; WLAN-21, WLAN-22 | — | src/presentation/animation/land_holster.cpp | WLAN-22: a drawn weapon stays out this long after the last decision frame the unit fought.; basis: reviewed |
| Holster_Transition_Time_In_Secs | applied | whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-20; WLAN-21, WLAN-23 | — | src/presentation/animation/land_holster.cpp | WLAN-21, WLAN-23: the length of a draw or holster in logical frames, rounded.; basis: reviewed |
| Is_Generic_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Minor_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| IS_Named_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Sellable | applied | whole class (src/campaign/setup.cpp) | none recorded | — | src/campaign/setup.cpp | Sale permission at galactic production setup (GHUD-S84): Sellable_Never refuses, Sellable_Always overrides the hero and super weapon default. No numbered rule names the tag.; basis: reviewed |
| Is_Sprite | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| IsDeathClone | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| PathFrameDelay | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Presence_Range | applied | whole class (apps/viewer/src/live_session_presence.cpp); whole class (src/presentation/animation/land_presence.cpp) | WLAN-15, WLAN-19; WLAN-15 | — | apps/viewer/src/live_session_presence.cpp; src/presentation/animation/land_presence.cpp | WLAN-15: an IMPOSING_PRESENCE source reaches the reacting units inside the box of half-width Presence_Range; the land viewer services it (WLAN-19).; basis: reviewed |
| Ranking_In_Category | partial | eligible live land skirmish speakers (apps/viewer/src/battle_audio_events.cpp); missing: unbound definitions and objects outside local land selection | BA-L-02 | 10870 | apps/viewer/src/battle_audio_events.cpp | The local land roster supplies one eligible member per selected squad for ranking and event selection.; basis: reviewed |
| Spin_Away_On_Death | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Spin_Away_On_Death_Chance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Spin_Away_On_Death_Time | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unique_Space_Unit | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/GUI_Activated_Ability_Name/@Editor_Ignore | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## GroundStructure

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Bombing_Run_Prevention_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| CanCellStack | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Close_Enough_Angle_For_Move_Start | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Dynamic_Transform_Delay_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Dynamic_Transform_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Fire_Category_Restrictions | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Community_Property | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Maximum_Destruction_Survivor_Count | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Minimum_Destruction_Survivor_Count | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## GroundVehicle

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Allow_Opportunity_Fire_When_Idle | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Conversion_Ability_Changes_To_Enemy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Destroy_When_Child_Dies | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Fire_Range_Distance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Harass_Enemy_Exclusion_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Combustible | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Force_Sensitive | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Generic_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Named_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Sellable | applied | whole class (src/campaign/setup.cpp) | none recorded | — | src/campaign/setup.cpp | Sale permission at galactic production setup (GHUD-S84): Sellable_Never refuses, Sellable_Always overrides the hero and super weapon default. No numbered rule names the tag.; basis: reviewed |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Redirect_Blaster_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## GroundWarCompany

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## GroundWarFormation

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## GroundWarTemplate

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Has_Space_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Ranking_In_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## HardPoint

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Allow_Opportunity_Fire_When_Idle/@Editor_Ignore | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Allow_Opportunity_Fire_When_Targeting/@Editor_Ignore | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Black_Sun_Laser_Cannon_Fire | foc-ignores | application not recorded | — | — | — | SG-CLS-04: no original object-definition handler or game tag consumer exists for this authored legacy name; fresh table/string/symbol checks are negative. This is not an alias for a similarly named supported behavior or field.; DCL-LEGACY; basis: reviewed |
| Fire_Category_Restrictions/@Editor_Ignore | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Inaccuracy_Distance/@Editor_Ignore | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Inaccuracy_Distance/@Editor_Mod_Addition | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Inaccuracy_Distance/@Editor_Mod_Multiplication | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Max_Recharge_Seconds/@Editor_Ignore | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Max_Recharge_Seconds/@Editor_Mod_Addition | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Max_Recharge_Seconds/@Editor_Mod_Multiplication | foc-ignores | application not recorded | — | — | — | Runtime float field mapping reads only element text; the editor multiplication attribute does not alter the effective value (docs/behaviour/walks/mod-loading.md HPE-01).; HPE-01; basis: reviewed |
| Fire_Min_Range_Distance/@Editor_Ignore | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Min_Recharge_Seconds/@Editor_Ignore | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Min_Recharge_Seconds/@Editor_Mod_Addition | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Min_Recharge_Seconds/@Editor_Mod_Multiplication | foc-ignores | application not recorded | — | — | — | Runtime float field mapping reads only element text; the editor multiplication attribute does not alter the effective value (docs/behaviour/walks/mod-loading.md HPE-01).; HPE-01; basis: reviewed |
| Fire_Pulse_Count/@Editor_Ignore | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Pulse_Count/@Editor_Mod_Multiplication | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Pulse_Delay_Seconds/@Editor_Ignore | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Pulse_Delay_Seconds/@Editor_Mod_Multiplication | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Range_Distance/@Editor_Ignore | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Range_Distance/@Editor_Mod_Addition | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Fire_Range_Distance/@Editor_Mod_Multiplication | foc-ignores | application not recorded | — | — | — | Runtime float field mapping reads only element text; the editor multiplication attribute does not alter the effective value (docs/behaviour/walks/mod-loading.md HPE-01).; HPE-01; basis: reviewed |
| Fire_When_In_Defend_Mode | applied | loaded space hardpoint weapons (src/sim/tactical/combat_internal.hpp) | W-13, WAB-81 | — | src/sim/tactical/combat_internal.hpp | basis: reviewed |
| Fire_When_In_Turbo_Mode | applied | loaded space hardpoint weapons (src/sim/tactical/combat_internal.hpp) | W-13, WAB-81 | — | src/sim/tactical/combat_internal.hpp | basis: reviewed |
| Harass_Enemy_Exclusion_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Randomize_Between_Fire_Bones/@Editor_Ignore | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Turret_Elevate_Extent_Degrees/@Editor_Ignore | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Turret_Rotate_Extent_Degrees/@Editor_Ignore | foc-ignores | application not recorded | — | — | — | The debug build maps this hardpoint field from child text; this editor attribute neither suppresses the runtime value nor changes its arithmetic (HPE-02).; HPE-02; basis: reviewed |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Hero_Clash

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Clash_Actions/Move_Action/Action_Objec | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Clash_Actions/Special_Ability_Action/Action_Objec | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Hero_Unit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Allow_Idle_When_Moving | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CanCellStack | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Close_Enough_Angle_For_Move_Start | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Dynamic_Transform_Delay_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Dynamic_Transform_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| MaxJiggleDistance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## HeroClashType

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Clash_Actions | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## HeroCompany

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Death_Leave_Hulk_Behind | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Space_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Sellable | applied | whole class (src/campaign/setup.cpp) | none recorded | — | src/campaign/setup.cpp | Sale permission at galactic production setup (GHUD-S84): Sellable_Never refuses, Sellable_Always overrides the hero and super weapon default. No numbered rule names the tag.; basis: reviewed |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Space_Full_Stop_Command | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Ability/Expiration_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Mod_Multiplier | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Vehicle_Thief_Inside_Clone | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## HeroUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Converted_To_Enemy_Die_Time_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Destruction_Survivors | partial | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp); missing: land HeroUnit | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08, DS-11 | 6215 | src/sim/tactical/session_destruction_survivors.cpp | docs/behaviour/destruction-survivors.md DS-11: read for every space body, whatever its class; the rules name no class condition, not checked class by class against the original.; basis: reviewed |
| Encyclopedia_Good_Against | applied | whole class (src/presentation/ui/hud_shell.cpp) | none recorded | 6215 | src/presentation/ui/hud_shell.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Encyclopedia_Vulnerable_To | applied | whole class (src/presentation/ui/hud_shell.cpp) | none recorded | 6215 | src/presentation/ui/hud_shell.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Has_Space_Evaluator | partial | ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); new ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); admitted ordinary live space body evaluator metadata (src/skirmish/ai.cpp); missing: deployment of this definition into the live space view when it is map-only, abstract or carried | GS-10, SG-AI-01; GS-10, SG-AI-01; GS-10, SG-AI-01 | 6215 | src/script/foc/tactical_ai_world.hpp; src/skirmish/ai.cpp | The shared effective flag reader, AI type adapter and goal-target providers do not look at the XML element label (SG-CLS-01/02), so a hero body that is already admitted to the live space view is covered (SG-AI-01). Whether this definition is admitted at all is a separate qualification; an authored flag alone does not deploy it. Owning lane: SK.; basis: reviewed |
| Is_Combustible | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Generic_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Minor_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Sellable | applied | whole class (src/campaign/setup.cpp) | none recorded | — | src/campaign/setup.cpp | Sale permission at galactic production setup (GHUD-S84): Sellable_Never refuses, Sellable_Always overrides the hero and super weapon default. No numbered rule names the tag.; basis: reviewed |
| Is_Sprite | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Space_Full_Stop_Command | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 4532 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |

## HomeWorldObjects

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| HomeWorldObject/@Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Include_In_UI_Map_Header | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Is_Marker | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Is_Named_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| HomeWorldObject/Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| HomeWorldObject/Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| HomeWorldObject/Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Indigenous_Passive

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Allow_Idle_When_Moving | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Can_Indigenous_Passive_Stop | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Can_Indigenous_Unit_Stop | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Close_Enough_Angle_For_Move_Start | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| MaxJiggleDistance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Walk_Transition | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Indigenous_Structure

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Indigenous_Unit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Disable_Force_Abilities_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Good_Against | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Vulnerable_To | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Force_Sensitive | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Stealth_Capable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## InfoMarker

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Item

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ability_Names | partial | campaign space tactical abilities (src/sim/tactical/abilities.cpp); missing: land and other unqualified consumers | WGEP-145 | 6241 | src/sim/tactical/abilities.cpp | WGEP-145: campaign space uses the authored market identity and owner purchase state; other domains remain open.; basis: auto |
| Localized_Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Localized_Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Uncommon_Price_Multiplier | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Used_By_Units | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## LandBombingUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## LandPrimarySkydome

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## LocalisationData

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @xmlns:xsd | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| @xmlns:xsi | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Localisation/@Key | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Localisation/TranslationData/Translation | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Localisation/TranslationData/Translation/@Language | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Marker

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Bombing_Run_Prevention_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Defense_Mod | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Destroy_When_Child_Dies | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## MarkerMisc

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cash_Point_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cash_Point_Transition_Time_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Marker | applied | whole class (src/scene/space_population.cpp) | none recorded | 6215 | src/scene/space_population.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## MarkerMode

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Secondary_Objective | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## MarkerReinforcement

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Land static marker HIDE_WHEN_FOGGED is read and published to the snapshot; presentation consumer pending L6 P2 fog presentation. DUMMY_TOOLTIP is read as presentation data; its consumer is pending.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Include_In_UI_Map_Header | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## MarkerSecondary

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## MarkerToRemove

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Include_In_UI_Map_Header | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Marker | applied | whole class (src/scene/space_population.cpp) | none recorded | 6215 | src/scene/space_population.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Marker_For_Specific_Object_Type | applied | whole class (src/skirmish/inputs.cpp) | none recorded | 6215 | src/skirmish/inputs.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Mega_Files

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Info | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Info/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Info/@Version | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## MenuObject

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## MilitiaMarker

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## MiscObject

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Disable_Force_Abilities_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Good_Against | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Vulnerable_To | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Ion_Storm | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Nebula | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Sellable | applied | whole class (src/campaign/setup.cpp) | none recorded | — | src/campaign/setup.cpp | Sale permission at galactic production setup (GHUD-S84): Sellable_Never refuses, Sellable_Always overrides the hero and super weapon default. No numbered rule names the tag.; basis: reviewed |
| Maximum_Destruction_Survivor_Count | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Minimum_Destruction_Survivor_Count | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| OverridePassability | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Ranking_In_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Sort_Order_Adjust | foc-ignores | application not recorded | — | — | — | TCFA-17: debug-build tag-table and whole-image string lookup found no parser or consumer for this authored name; preserve the existing ignored-tag disposition.; DB-NOTAG |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## Mission_Object

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 1450 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| CategoryMask | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Close_Enough_Angle_For_Move_Start | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Exit_Door_Angle_Degrees | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Exit_Door_Distance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Space_Evaluator | partial | ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); new ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); admitted ordinary live space body evaluator metadata (src/skirmish/ai.cpp); missing: deployment of this definition into the live space view when it is map-only, abstract or carried | GS-10, SG-AI-01; GS-10, SG-AI-01; GS-10, SG-AI-01 | 6215 | src/script/foc/tactical_ai_world.hpp; src/skirmish/ai.cpp | The shared effective flag reader, AI type adapter and goal-target providers do not look at the XML element label (SG-CLS-01/02), so a mission object body that is already admitted to the live space view is covered (SG-AI-01). Whether this definition is admitted at all is a separate qualification; an authored flag alone does not deploy it. Owning lane: SK.; basis: reviewed |
| Is_Dummy | partial | ordinary otherwise eligible space freestore objects; special weapons are exempt (src/script/foc/ai_engine.cpp); eligible loaded space current types (src/units/unit_tables_decode.cpp); resolved runtime squadron team containers (src/units/unit_tables_profiles.cpp); missing: land freestore admission, objects and behavior shapes outside the loaded space type closure | DCL-01; DCL-01; DCL-01 | 650 | src/script/foc/ai_engine.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | DCL-01: current-type Is_Dummy excludes ordinary otherwise eligible space freestore objects, with the independent SPECIAL_WEAPON exemption. Logical purchases use their runtime container metadata. This does not implement arbitrary class/behavior admission or a render/creation gate.; basis: reviewed |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Size_Value | foc-ignores | application not recorded | — | — | — | The debug build parses this object-type field, initializes it and copies it, but has no gameplay reader; no space-skirmish eligibility or size rule is driven by it (WPR-81).; WPR-81; basis: reviewed |
| SpaceBehavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 4532 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Use_Special_Submit_Rules | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## MoveAction

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Move_Max_Distance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Move_Min_Distance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Move_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Move_Use_Jetpack | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## MultiplayerStructureMarker

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## MusicEvent

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Play_Sequentially | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Particle

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Nebula | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Maximum_Destruction_Survivor_Count | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Minimum_Destruction_Survivor_Count | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## Planet

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Corruption_2_Tactical_Script_Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: GC.; basis: auto |
| Corruption_3_Tactical_Script_Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: GC.; basis: auto |
| Reduce_Production_Time_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Polemarchus_Prop

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Projectile

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Allow_Idle_When_Moving | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Dynamic_Transform_Delay_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Dynamic_Transform_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Not_Really_Selectable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## Prop_Barricade

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Bespin

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Christophis

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_CANTO

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Dantooine

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Desert

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Desert_City

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Flags

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Forest

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Generic

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_GroundStructure

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Prop_Community_Industrial

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Mon_Cala

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Muunilinst

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Naboo

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Raxus

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Ships

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Ships_CW

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Snow

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Space

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Temperate_Town

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Urban

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Urban_Ruins

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Community_Water

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Coruscant

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Dantooine

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Desert

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Forest

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Disable_Force_Abilities_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Branched_Map_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Geonosis

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Hoth

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Industrial

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Jungle

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Kamino

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Kashyyyk

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Misc

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Death_By_TSW_Replacements | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Branched_Map_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Naboo

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Ord_Mantell

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Pantora

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Plant

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Remake_CWH

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Prop_Remake_CWH/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Prop_Remake_CWH/Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Prop_Remake_CWH/Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Prop_Remake_CWH/Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Prop_Remake_CWH/LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_RhenVar

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Rock

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Serenno

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Terrain

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Townbuilding

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Include_In_UI_Map_Header | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Branched_Map_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Community_Property | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| OverridePassability | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Tree

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Umbara

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Vehicle

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Harass_Enemy_Exclusion_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Vehicles

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Prop_Wildlife

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Allow_Idle_When_Moving | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Indigenous_Unit_Stop | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Close_Enough_Angle_For_Move_Start | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Harass_Enemy_Exclusion_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| MaxJiggleDistance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Walk_Transition | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Aquatic

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Banner

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## Props_Base

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Bastion

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_BBS

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Destroy_When_Child_Dies | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Destruction_Survivors | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Buildings

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Buildings_Damaged

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_CamoNet

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Camp

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Christophsis

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_City_Scape

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Corellia

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Coresaga

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Corpse

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Coruscant

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Crate

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## Props_Desert

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Factory

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Farm

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Fence

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Fern

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Flora

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_For_Mappers

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Props_For_Mappers/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Props_For_Mappers/Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Props_For_Mappers/Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Props_For_Mappers/LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Props_For_Mappers/Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_FotR

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_FotROnly

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Impassable_Asteroid | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Foundation

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Generic

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Is_Asteroid_Field | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Nebula | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Industrial

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## Props_Interface

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Jungle

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Junk

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Landing_Pad

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Lights

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Murkhana

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Mygeeto

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Naboo

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Onderon

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Phaeda

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Pipes

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_PortedAotR

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Beacon_Lifetime_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Death_By_TSW_Replacements | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Disable_Force_Abilities_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Asteroid_Field | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Branched_Map_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Editor_Placed | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Impassable_Asteroid | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Ion_Storm | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Nebula | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## Props_PortedAotR_Snow

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_PortedAotR_Water

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_RAW

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## Props_RhenVar

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Rocks

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Ruins

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Ships_Old_Rep

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Snow

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Space

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Asteroid_Field | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Space_Asteroids

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Asteroid_Field | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Impassable_Asteroid | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Space_Low_Orbit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Death_By_TSW_Replacements | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Space_Moon

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Space_Nebula

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Ion_Storm | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Nebula | applied | whole class (src/scene/space_population.cpp) | none recorded | 6215 | src/scene/space_population.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |

## Props_Space_Planets

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Space_Stations

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Impassable_Asteroid | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Space_Structure

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Stargate

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Death_By_TSW_Replacements | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Asteroid_Field | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Branched_Map_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Impassable_Asteroid | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Ion_Storm | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Nebula | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Street_Decor

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_SubUrb

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Super

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Swamp

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Tatooine

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Temperate

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Temple

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Temple_Statues

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Theed

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Train

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Tree_Maples

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Tree_Palms

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Tree_Pines

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Trees_Other

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Turrets

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Umbara

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Urban

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Urban_RaW2

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Village

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Volcanic

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Walls

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Water

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Wave

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 1450 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| CategoryMask | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Death_Leave_Hulk_Behind | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Vulnerable_To | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Space_Evaluator | partial | ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); new ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); admitted ordinary live space body evaluator metadata (src/skirmish/ai.cpp); missing: deployment of this definition into the live space view when it is map-only, abstract or carried | GS-10, SG-AI-01; GS-10, SG-AI-01; GS-10, SG-AI-01 | 6215 | src/script/foc/tactical_ai_world.hpp; src/skirmish/ai.cpp | The shared effective flag reader, AI type adapter and goal-target providers do not look at the XML element label (SG-CLS-01/02), so a wave prop body that is already admitted to the live space view is covered (SG-AI-01). Whether this definition is admitted at all is a separate qualification; an authored flag alone does not deploy it. Owning lane: SK.; basis: reviewed |
| Is_Community_Property | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Dummy | partial | ordinary otherwise eligible space freestore objects; special weapons are exempt (src/script/foc/ai_engine.cpp); eligible loaded space current types (src/units/unit_tables_decode.cpp); resolved runtime squadron team containers (src/units/unit_tables_profiles.cpp); missing: land freestore admission, objects and behavior shapes outside the loaded space type closure | DCL-01; DCL-01; DCL-01 | 650 | src/script/foc/ai_engine.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | DCL-01: current-type Is_Dummy excludes ordinary otherwise eligible space freestore objects, with the independent SPECIAL_WEAPON exemption. Logical purchases use their runtime container metadata. This does not implement arbitrary class/behavior admission or a render/creation gate.; basis: reviewed |
| Is_Impassable_Asteroid | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Next_Level_Base | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Prev_Level_Base | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ranking_In_Category | partial | selected live physical ship or craft speakers (apps/viewer/src/battle_audio_events.cpp); resolved loaded space voice types (apps/viewer/src/battle_audio_prepare.cpp); category-admitted space command speakers (src/presentation/audio/sfx.cpp); missing: galactic portrait, stack and hero ordering consumers outside this voice audit, land consumers, logical squadron-root ranking (BA-24 resolves the leading live craft), map-only or other objects outside the loaded physical speaker closure | BA-20, BA-24; BA-20; BA-20 | 4532 | apps/viewer/src/battle_audio_events.cpp; apps/viewer/src/battle_audio_prepare.cpp; src/presentation/audio/sfx.cpp | The shared audio preparation reads resolved type ranking without an element-label gate; BA-20 consumes it for a live category-admitted physical speaker. BA-24 uses the squadron leader craft, so this audit does not claim root-container ranking or galactic ordering.; basis: reviewed |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Size_Value | foc-ignores | application not recorded | — | — | — | The debug build parses this object-type field, initializes it and copies it, but has no gameplay reader; no space-skirmish eligibility or size rule is driven by it (WPR-81).; WPR-81; basis: reviewed |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Space_Full_Stop_Command | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 4532 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## Props_Wreck

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Wreckage

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Z_Jungle

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Z_Unique

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Props_Z_Urban

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## RadarMap

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Land_Position_LeftTop | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Land_Position_RightBottom | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Space_Position_LeftTop | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Space_Position_RightBottom | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## SecondaryStructure

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Is_Named_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Place_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Requires_Base_Power | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## SecondaryStructure, SpaceUnit, SpecialStructure

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Fire_Category_Restrictions | foc-ignores | application not recorded | — | — | — | This field is unregistered at the authored scope. It is not an alias or inherited default for the corresponding weapon field. The valid field at its registered scope retains its own consumer and coverage.; debug build: object-definition and hardpoint entry mapping use separate typed tables with no fallback for an unknown key; Fire_Category_Restrictions is in the hardpoint table only (ET-T060, not ET-T053) (docs/behaviour/walks/mod-loading.md HPA-01).; basis: reviewed |

## SFXEvent

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Max_Pan2D | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Max_Postdelay | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Min_Pan2D | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Min_Postdelay | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## SkirmishSpaceUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 4532 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## SkirmishSquadron

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## SkirmishUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## Space_Indigenous_Unit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Behavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 1450 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| CategoryMask | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Destruction_Survivors | applied | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp) | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08, DS-11 | — | src/sim/tactical/session_destruction_survivors.cpp | docs/behaviour/destruction-survivors.md DS-11: read for every space body, whatever its class; the rules name no class condition, not checked class by class against the original.; basis: reviewed |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Has_Space_Evaluator | partial | ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); new ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); admitted ordinary live space body evaluator metadata (src/skirmish/ai.cpp); missing: deployment of this definition into the live space view when it is map-only, abstract or carried | GS-10, SG-AI-01; GS-10, SG-AI-01; GS-10, SG-AI-01 | 6215 | src/script/foc/tactical_ai_world.hpp; src/skirmish/ai.cpp | The shared effective flag reader, AI type adapter and goal-target providers do not look at the XML element label (SG-CLS-01/02), so a indigenous unit body that is already admitted to the live space view is covered (SG-AI-01). Whether this definition is admitted at all is a separate qualification; an authored flag alone does not deploy it. Owning lane: LS.; basis: reviewed |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Size_Value | foc-ignores | application not recorded | — | — | — | The debug build parses this object-type field, initializes it and copies it, but has no gameplay reader; no space-skirmish eligibility or size rule is driven by it (WPR-81).; WPR-81; basis: reviewed |
| SpaceBehavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 4532 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |

## Space_Unit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## SpaceBuildable

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Base_Level | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Dynamic_Transform_Delay_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Dynamic_Transform_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Marker | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Next_Level_Base | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Next_Level_Default | foc-ignores | application not recorded | — | — | — | SG-CLS-04: no original object-definition handler or game tag consumer exists for this authored legacy name; fresh table/string/symbol checks are negative. This is not an alias for a similarly named supported behavior or field.; DCL-LEGACY; basis: reviewed |
| Prev_Level_Base | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Prev_Level_Default | foc-ignores | application not recorded | — | — | — | SG-CLS-04: no original object-definition handler or game tag consumer exists for this authored legacy name; fresh table/string/symbol checks are negative. This is not an alias for a similarly named supported behavior or field.; DCL-LEGACY; basis: reviewed |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Ship_Class | applied | whole class (apps/viewer/src/world_ui_prepare.cpp) | none recorded | 6215 | apps/viewer/src/world_ui_prepare.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Sort_Order_Adjust | foc-ignores | application not recorded | — | — | — | TCFA-17: debug-build tag-table and whole-image string lookup found no parser or consumer for this authored name; preserve the existing ignored-tag disposition.; DB-NOTAG |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## SpaceBuildable, SpaceUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Fire_Range_Distance | foc-ignores | application not recorded | — | — | — | This field is unregistered at the authored scope. It is not an alias or inherited default for the corresponding weapon field. The valid field at its registered scope retains its own consumer and coverage.; debug build: object-definition and hardpoint entry mapping use separate typed tables with no fallback for an unknown key; Fire_Range_Distance is in the hardpoint table only (ET-T060, not ET-T053) (docs/behaviour/walks/mod-loading.md HPA-01).; basis: reviewed |

## SpaceFauna

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Allow_Idle_When_Moving | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 1450 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| CategoryMask | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Encyclopedia_Good_Against | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Vulnerable_To | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Space_Evaluator | partial | ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); new ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); admitted ordinary live space body evaluator metadata (src/skirmish/ai.cpp); missing: deployment of this definition into the live space view when it is map-only, abstract or carried | GS-10, SG-AI-01; GS-10, SG-AI-01; GS-10, SG-AI-01 | 6215 | src/script/foc/tactical_ai_world.hpp; src/skirmish/ai.cpp | The shared effective flag reader, AI type adapter and goal-target providers do not look at the XML element label (SG-CLS-01/02), so a space fauna body that is already admitted to the live space view is covered (SG-AI-01). Whether this definition is admitted at all is a separate qualification; an authored flag alone does not deploy it. Owning lane: SK.; basis: reviewed |
| Is_Dummy | partial | ordinary otherwise eligible space freestore objects; special weapons are exempt (src/script/foc/ai_engine.cpp); eligible loaded space current types (src/units/unit_tables_decode.cpp); resolved runtime squadron team containers (src/units/unit_tables_profiles.cpp); missing: land freestore admission, objects and behavior shapes outside the loaded space type closure | DCL-01; DCL-01; DCL-01 | 650 | src/script/foc/ai_engine.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | DCL-01: current-type Is_Dummy excludes ordinary otherwise eligible space freestore objects, with the independent SPECIAL_WEAPON exemption. Logical purchases use their runtime container metadata. This does not implement arbitrary class/behavior admission or a render/creation gate.; basis: reviewed |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Ranking_In_Category | partial | selected live physical ship or craft speakers (apps/viewer/src/battle_audio_events.cpp); resolved loaded space voice types (apps/viewer/src/battle_audio_prepare.cpp); category-admitted space command speakers (src/presentation/audio/sfx.cpp); missing: galactic portrait, stack and hero ordering consumers outside this voice audit, land consumers, logical squadron-root ranking (BA-24 resolves the leading live craft), map-only or other objects outside the loaded physical speaker closure | BA-20, BA-24; BA-20; BA-20 | 4532 | apps/viewer/src/battle_audio_events.cpp; apps/viewer/src/battle_audio_prepare.cpp; src/presentation/audio/sfx.cpp | The shared audio preparation reads resolved type ranking without an element-label gate; BA-20 consumes it for a live category-admitted physical speaker. BA-24 uses the squadron leader craft, so this audit does not claim root-container ranking or galactic ordering.; basis: reviewed |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Size_Value | foc-ignores | application not recorded | — | — | — | The debug build parses this object-type field, initializes it and copies it, but has no gameplay reader; no space-skirmish eligibility or size rule is driven by it (WPR-81).; WPR-81; basis: reviewed |
| Space_Full_Stop_Command | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 4532 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| Spin_Away_On_Death | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## SpaceHero

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Encyclopedia_Good_Against | applied | whole class (src/presentation/ui/hud_shell.cpp) | none recorded | 6215 | src/presentation/ui/hud_shell.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Vulnerable_To | applied | whole class (src/presentation/ui/hud_shell.cpp) | none recorded | 6215 | src/presentation/ui/hud_shell.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Is_Named_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Ranking_In_Category | partial | selected live physical ship or craft speakers (apps/viewer/src/battle_audio_events.cpp); resolved loaded space voice types (apps/viewer/src/battle_audio_prepare.cpp); category-admitted space command speakers (src/presentation/audio/sfx.cpp); missing: galactic portrait, stack and hero ordering consumers outside this voice audit, land consumers, logical squadron-root ranking (BA-24 resolves the leading live craft), map-only or other objects outside the loaded physical speaker closure | BA-20, BA-24; BA-20; BA-20 | 4532 | apps/viewer/src/battle_audio_events.cpp; apps/viewer/src/battle_audio_prepare.cpp; src/presentation/audio/sfx.cpp | The shared audio preparation reads resolved type ranking without an element-label gate; BA-20 consumes it for a live category-admitted physical speaker. BA-24 uses the squadron leader craft, so this audit does not claim root-container ranking or galactic ordering.; basis: reviewed |
| SpaceBehavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 4532 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## SpaceProp

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Dynamic_Transform_Delay_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Dynamic_Transform_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Space_Evaluator | partial | ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); new ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); admitted ordinary live space body evaluator metadata (src/skirmish/ai.cpp); missing: deployment of this definition into the live space view when it is map-only, abstract or carried | GS-10, SG-AI-01; GS-10, SG-AI-01; GS-10, SG-AI-01 | 6215 | src/script/foc/tactical_ai_world.hpp; src/skirmish/ai.cpp | The shared effective flag reader, AI type adapter and goal-target providers do not look at the XML element label (SG-CLS-01/02), so a space prop body that is already admitted to the live space view is covered (SG-AI-01). Whether this definition is admitted at all is a separate qualification; an authored flag alone does not deploy it. Owning lane: SK.; basis: reviewed |
| Is_Dummy | partial | ordinary otherwise eligible space freestore objects; special weapons are exempt (src/script/foc/ai_engine.cpp); eligible loaded space current types (src/units/unit_tables_decode.cpp); resolved runtime squadron team containers (src/units/unit_tables_profiles.cpp); missing: land freestore admission, objects and behavior shapes outside the loaded space type closure | DCL-01; DCL-01; DCL-01 | 650 | src/script/foc/ai_engine.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | DCL-01: current-type Is_Dummy excludes ordinary otherwise eligible space freestore objects, with the independent SPECIAL_WEAPON exemption. Logical purchases use their runtime container metadata. This does not implement arbitrary class/behavior admission or a render/creation gate.; basis: reviewed |
| Is_Interdictor | foc-ignores | application not recorded | — | — | — | SG-CLS-04: no original object-definition handler or game tag consumer exists for this authored legacy name; fresh table/string/symbol checks are negative. This is not an alias for a similarly named supported behavior or field.; DCL-LEGACY; basis: reviewed |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Size_Value | foc-ignores | application not recorded | — | — | — | The debug build parses this object-type field, initializes it and copies it, but has no gameplay reader; no space-skirmish eligibility or size rule is driven by it (WPR-81).; WPR-81; basis: reviewed |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## SpaceProp_Breakoff

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sort_Order_Adjust | foc-ignores | application not recorded | — | — | — | TCFA-17: debug-build tag-table and whole-image string lookup found no parser or consumer for this authored name; preserve the existing ignored-tag disposition.; DB-NOTAG |
| SpaceBehavior | applied | whole class (apps/viewer/src/battle_source_local.cpp); whole class (apps/viewer/src/battle_source_replay.cpp); whole class (src/scene/idle_tags.cpp) | FW-24; FW-24; BP-31, R-ROT-01, RO-1 | 6215 | apps/viewer/src/battle_source_local.cpp; apps/viewer/src/battle_source_replay.cpp; src/scene/idle_tags.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## SpaceProp_LowOrbit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Death_By_TSW_Replacements | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## SpaceProp_Obstacle

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Asteroid_Field | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Impassable_Asteroid | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Ion_Storm | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Nebula | applied | whole class (src/scene/space_population.cpp) | none recorded | 6215 | src/scene/space_population.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Sort_Order_Adjust | foc-ignores | application not recorded | — | — | — | TCFA-17: debug-build tag-table and whole-image string lookup found no parser or consumer for this authored name; preserve the existing ignored-tag disposition.; DB-NOTAG |
| SpaceBehavior | applied | whole class (apps/viewer/src/battle_source_local.cpp); whole class (apps/viewer/src/battle_source_replay.cpp); whole class (src/scene/idle_tags.cpp) | FW-24; FW-24; BP-31, R-ROT-01, RO-1 | 6215 | apps/viewer/src/battle_source_local.cpp; apps/viewer/src/battle_source_replay.cpp; src/scene/idle_tags.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## SpaceProp_Planet

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Death_By_TSW_Replacements | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## SpaceProp_PlanetScape

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Death_By_TSW_Replacements | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## SpaceProp_Ship

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## SpaceProps_Ships

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| SpaceProp_Ship/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceProp_Ship/Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## SpaceStructure

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## SpaceTurret

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## SpaceUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Allow_Idle_When_Moving | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Only_One | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Destruction_Survivors | applied | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp) | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08 | — | src/sim/tactical/session_destruction_survivors.cpp | Debug build, docs/behaviour/destruction-survivors.md: weighted/count-controlled space company births, owner affiliation, no reinforcement admission, and victory-before-removal under DS-T1; land remains outside this slice.; basis: reviewed |
| Exit_Door_Angle_Degrees | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Exit_Door_Distance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Healing_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Community_Property | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Dummy | partial | ordinary otherwise eligible space freestore objects; special weapons are exempt (src/script/foc/ai_engine.cpp); eligible loaded space current types (src/units/unit_tables_decode.cpp); resolved runtime squadron team containers (src/units/unit_tables_profiles.cpp); missing: land freestore admission, objects and behavior shapes outside the loaded space type closure | DCL-01; DCL-01; DCL-01 | 650 | src/script/foc/ai_engine.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | DCL-01: current-type Is_Dummy excludes ordinary otherwise eligible space freestore objects, with the independent SPECIAL_WEAPON exemption. Logical purchases use their runtime container metadata. This does not implement arbitrary class/behavior admission or a render/creation gate.; basis: reviewed |
| Is_Named_Hero | applied | build-list load fixup types (src/units/galactic_types.cpp) | WGEP-158 | — | src/units/galactic_types.cpp | basis: reviewed |
| Is_Sellable | applied | whole class (src/campaign/setup.cpp) | none recorded | — | src/campaign/setup.cpp | Sale permission at galactic production setup (GHUD-S84): Sellable_Never refuses, Sellable_Always overrides the hero and super weapon default. No numbered rule names the tag.; basis: reviewed |
| Is_Sprite | foc-ignores | application not recorded | — | — | — | SG-CLS-04: no original object-definition handler or game tag consumer exists for this authored legacy name; fresh table/string/symbol checks are negative. This is not an alias for a similarly named supported behavior or field.; DCL-LEGACY; basis: reviewed |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| MoveAttackWhileStopped | todo | application not recorded | — | 7743 | — | No reader. Stopped craft flight versus idle and formation state.; basis: reviewed |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Not_Really_Selectable | partial | loaded tactical player selection (src/presentation/ui/selection.cpp); loaded tactical player selection (src/units/unit_tables_profiles.cpp); missing: objects outside the loaded tactical closure | SEL-MOD-01; SEL-MOD-01, WNO-37 | 6215 | src/presentation/ui/selection.cpp; src/units/unit_tables_profiles.cpp | Effective authored denial gates player selection while preserving behavior-based mouse contacts and bracket admission; runtime teams use their resolved team type and obstacle types use the same selection loader.; basis: reviewed |
| Place_At_Every_Specific_Marker_Position | foc-ignores | application not recorded | — | — | — | SG-CLS-04: no original object-definition handler or game tag consumer exists for this authored legacy name; fresh table/string/symbol checks are negative. This is not an alias for a similarly named supported behavior or field.; DCL-LEGACY; basis: reviewed |
| Secondary_Objective | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sort_Order_Adjust | foc-ignores | application not recorded | — | — | — | TCFA-17: debug-build tag-table and whole-image string lookup found no parser or consumer for this authored name; preserve the existing ignored-tag disposition.; DB-NOTAG |
| Stealth_Capable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Tractor_Beam_Attack_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Ability/Effective_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Expiration_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Must_Be_Bought_On_Black_Market | partial | campaign space tactical abilities (src/sim/tactical/abilities.cpp); missing: land and other unqualified consumers | WGEP-145 | 6241 | src/sim/tactical/abilities.cpp | WGEP-145: campaign space uses the authored market identity and owner purchase state; other domains remain open.; basis: auto |
| Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Use_Special_Submit_Rules | applied | ship (src/sim/tactical/session_tracking.cpp) | AV-24 | — | src/sim/tactical/session_tracking.cpp | In space the type never enters a tracking layer: other units' searches do not see it; its own searches are unchanged. |
| Vehicle_Thief_Inside_Clone | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## SpawnBuilding

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Special_Tags

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Disable_Force_Abilities_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Harass_Enemy_Exclusion_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Holster_Disable_Engine_Loops | applied | whole class (apps/viewer/src/battle_audio_events.cpp); whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-25; WLAN-20; WLAN-23, WLAN-25 | — | apps/viewer/src/battle_audio_events.cpp; src/presentation/animation/land_holster.cpp | WLAN-23, WLAN-25: a holster stops the engine loops and the end of a draw lets them play again.; basis: reviewed |
| Holster_Minimum_Drawn_Time_In_Secs | applied | whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-20; WLAN-21, WLAN-22 | — | src/presentation/animation/land_holster.cpp | WLAN-22: a drawn weapon stays out this long after the last decision frame the unit fought.; basis: reviewed |
| Holster_Transition_Time_In_Secs | applied | whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-20; WLAN-21, WLAN-23 | — | src/presentation/animation/land_holster.cpp | WLAN-21, WLAN-23: the length of a draw or holster in logical frames, rounded.; basis: reviewed |
| Presence_Range | applied | whole class (apps/viewer/src/live_session_presence.cpp); whole class (src/presentation/animation/land_presence.cpp) | WLAN-15, WLAN-19; WLAN-15 | — | apps/viewer/src/live_session_presence.cpp; src/presentation/animation/land_presence.cpp | WLAN-15: an IMPOSING_PRESENCE source reaches the reacting units inside the box of half-width Presence_Range; the land viewer services it (WLAN-19).; basis: reviewed |

## Special_Unit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Close_Enough_Angle_For_Move_Start | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Converted_To_Enemy_Die_Time_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Good_Against | applied | whole class (src/presentation/ui/hud_shell.cpp) | none recorded | 6215 | src/presentation/ui/hud_shell.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Vulnerable_To | applied | whole class (src/presentation/ui/hud_shell.cpp) | none recorded | 6215 | src/presentation/ui/hud_shell.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| IsDeathClone | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| MaxJiggleDistance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Presence_Range | applied | whole class (apps/viewer/src/live_session_presence.cpp); whole class (src/presentation/animation/land_presence.cpp) | WLAN-15, WLAN-19; WLAN-15 | — | apps/viewer/src/live_session_presence.cpp; src/presentation/animation/land_presence.cpp | WLAN-15: an IMPOSING_PRESENCE source reaches the reacting units inside the box of half-width Presence_Range; the land viewer services it (WLAN-19).; basis: reviewed |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Ranking_In_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Vehicle_Thief_Inside_Clone | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Walk_Transition | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## SpecialAbilityData

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## SpecialStructure

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| @Descrtiption | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Additional_Multiplier_On_Mining_Colonies | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Death_By_TSW_Replacements | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Disable_Force_Abilities_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Good_Against | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Vulnerable_To | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Healing_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Named_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Sellable | applied | whole class (src/campaign/setup.cpp) | none recorded | — | src/campaign/setup.cpp | Sale permission at galactic production setup (GHUD-S84): Sellable_Never refuses, Sellable_Always overrides the hero and super weapon default. No numbered rule names the tag.; basis: reviewed |
| Maximum_Destruction_Survivor_Count | partial | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp); missing: land SpecialStructure | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08 | 6215 | src/sim/tactical/session_destruction_survivors.cpp | Debug build, docs/behaviour/destruction-survivors.md: weighted/count-controlled space company births, owner affiliation, no reinforcement admission, and victory-before-removal under DS-T1; land remains outside this slice.; basis: reviewed |
| Minimum_Destruction_Survivor_Count | partial | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp); missing: land SpecialStructure | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08 | 6215 | src/sim/tactical/session_destruction_survivors.cpp | Debug build, docs/behaviour/destruction-survivors.md: weighted/count-controlled space company births, owner affiliation, no reinforcement admission, and victory-before-removal under DS-T1; land remains outside this slice.; basis: reviewed |
| Next_Level_Base | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Next_Level_Default | foc-ignores | application not recorded | — | — | — | SG-CLS-04: no original object-definition handler or game tag consumer exists for this authored legacy name; fresh table/string/symbol checks are negative. This is not an alias for a similarly named supported behavior or field.; DCL-LEGACY; basis: reviewed |
| Prev_Level_Base | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Prev_Level_Default | foc-ignores | application not recorded | — | — | — | SG-CLS-04: no original object-definition handler or game tag consumer exists for this authored legacy name; fresh table/string/symbol checks are negative. This is not an alias for a similarly named supported behavior or field.; DCL-LEGACY; basis: reviewed |
| Reduce_Production_Time_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## SpecialStructures

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| HomeWorldObject/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| HomeWorldObject/Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| HomeWorldObject/Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| OrbitalStructure/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| OrbitalStructure/Base_Level | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| OrbitalStructure/Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| OrbitalStructure/Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| OrbitalStructure/Next_Level_Base | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| OrbitalStructure/Prev_Level_Base | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| OrbitalStructure/Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpecialStructures | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| StagStructure/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| StagStructure/Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| StagStructure/Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| StagStructure/Fire_Category_Restrictions | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| StagStructure/Place_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| StagStructure/Place_Other_Type_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| StagStructure/SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| StagStructure/Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| StagStructure/Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Squadron

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Available_In_Skirmish | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Only_One | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Combat_Power_Value | foc-ignores | application not recorded | — | — | — | SG-CLS-04: no original object-definition handler or game tag consumer exists for this authored legacy name; fresh table/string/symbol checks are negative. This is not an alias for a similarly named supported behavior or field.; DCL-LEGACY; basis: reviewed |
| Is_Force_Sensitive | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Generic_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Sellable | applied | whole class (src/campaign/setup.cpp) | none recorded | — | src/campaign/setup.cpp | Sale permission at galactic production setup (GHUD-S84): Sellable_Never refuses, Sellable_Always overrides the hero and super weapon default. No numbered rule names the tag.; basis: reviewed |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ranking_in_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## StarBase

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Base_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Death_By_TSW_Replacements | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | partial | space station attachment and ordinary direct upgrade creation (src/script/foc/tactical_ai.cpp); missing: other station script APIs and factories outside the admitted capability | SOS-01, SOS-40, SOS-42, SSU-01, SSU-02, SSU-03, SSU-04 | 3802 | src/script/foc/tactical_ai.cpp | Resolved station attachments run through the ordinary isolated lifecycle; base level, local-player query, authored tactical cost and direct ordinary upgrade creation support the station upgrade schedule. Other APIs and factory kinds remain explicit capability gaps; retail timing witness remains open.; basis: reviewed |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Sort_Order_Adjust | foc-ignores | application not recorded | — | — | — | TCFA-17: debug-build tag-table and whole-image string lookup found no parser or consumer for this authored name; preserve the existing ignored-tag disposition.; DB-NOTAG |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## Story

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Event/@Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Event/Event_Filter | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Event/EventParam2 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Event/Multiplayer | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## StoryParser

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Branch | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Event_Filter | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Event_Param1 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Event_Param2 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Event_Param3 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Event_Param4 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Event_Param5 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Event_Param6 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Event_Param7 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Event_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Inactive_Delay | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Multiplayer | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Perpetual | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param1 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param10 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param11 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param12 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param13 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param14 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param2 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param3 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param4 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param5 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param6 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param7 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param8 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param9 | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Param_List | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Reward_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Timeout | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## StoryTriggers

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Available_In_Skirmish | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Marker | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## StringFiles

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| File | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Sundered_Heart

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## SurvivalSpaceUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 4532 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## Tactical_Capturable

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Fine_Tune_Occupied_Passability | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Include_In_UI_Map_Header | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Community_Property | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Tactical_Structure

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## TargetingPrioritySet

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Hard_Point_Exclusions | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## TechBuilding

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## Template

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Allow_Idle_When_Moving | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Available_In_Skirmish | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Base_Level | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 1450 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| Bombing_Run_Prevention_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Only_One | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Contain_Heroes_During_Ground_Battle | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CanCellStack | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Combat_Power_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Converted_To_Enemy_Die_Time_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Corruption_1_Tactical_Script_Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Describe_Advantage | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Describe_Wildlife | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Destruction_Survivors | partial | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp); missing: land Template | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08, DS-11 | 6215 | src/sim/tactical/session_destruction_survivors.cpp | docs/behaviour/destruction-survivors.md DS-11: read for every space body, whatever its class; the rules name no class condition, not checked class by class against the original.; basis: reviewed |
| Display_Contained_Hero_Grab_Bars | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Good_Against | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Vulnerable_To | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Exit_Door_Angle_Degrees | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Exit_Door_Distance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Fine_Tune_Occupied_Passability | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Fire_Category_Restrictions | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Fires_Forward | partial | loaded space object weapons (src/sim/tactical/combat_fire.cpp); resolved loaded space types (src/units/unit_tables_profiles.cpp); missing: unadmitted and metadata-only types; land and galactic consumers | OW-04, RFL-15, W-09; OW-01, OW-04 | 7652 | src/sim/tactical/combat_fire.cpp; src/units/unit_tables_profiles.cpp | Selected loaded space object weapons retain the resolved flag and use facing-only creation under OW-04, skipping target-point, lead, scatter and cone work. Inheritance alone does not deploy a template, transport or dummy object; land and galactic consumers remain separate.; basis: reviewed |
| Force_Strength | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Has_Space_Evaluator | partial | ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); new ordinary live space goal targets (src/script/foc/tactical_ai_world.hpp); admitted ordinary live space body evaluator metadata (src/skirmish/ai.cpp); missing: deployment of this definition into the live space view when it is map-only, abstract or carried | GS-10, SG-AI-01; GS-10, SG-AI-01; GS-10, SG-AI-01 | 6215 | src/script/foc/tactical_ai_world.hpp; src/skirmish/ai.cpp | The shared effective flag reader, AI type adapter and goal-target providers do not look at the XML element label (SG-CLS-01/02), so a template body that is already admitted to the live space view is covered (SG-AI-01). Whether this definition is admitted at all is a separate qualification; an authored flag alone does not deploy it. Owning lane: SK.; basis: reviewed |
| Holster_Disable_Engine_Loops | applied | whole class (apps/viewer/src/battle_audio_events.cpp); whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-25; WLAN-20; WLAN-23, WLAN-25 | — | apps/viewer/src/battle_audio_events.cpp; src/presentation/animation/land_holster.cpp | WLAN-23, WLAN-25: a holster stops the engine loops and the end of a draw lets them play again.; basis: reviewed |
| Holster_Minimum_Drawn_Time_In_Secs | applied | whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-20; WLAN-21, WLAN-22 | — | src/presentation/animation/land_holster.cpp | WLAN-22: a drawn weapon stays out this long after the last decision frame the unit fought.; basis: reviewed |
| Holster_Transition_Time_In_Secs | applied | whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-20; WLAN-21, WLAN-23 | — | src/presentation/animation/land_holster.cpp | WLAN-21, WLAN-23: the length of a draw or holster in logical frames, rounded.; basis: reviewed |
| Include_In_UI_Map_Header | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Asteroid_Field | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Branched_Map_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Combustible | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Community_Property | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Dummy | partial | ordinary otherwise eligible space freestore objects; special weapons are exempt (src/script/foc/ai_engine.cpp); eligible loaded space current types (src/units/unit_tables_decode.cpp); resolved runtime squadron team containers (src/units/unit_tables_profiles.cpp); missing: land freestore admission, objects and behavior shapes outside the loaded space type closure | DCL-01; DCL-01; DCL-01 | 650 | src/script/foc/ai_engine.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | DCL-01: current-type Is_Dummy excludes ordinary otherwise eligible space freestore objects, with the independent SPECIAL_WEAPON exemption. Logical purchases use their runtime container metadata. This does not implement arbitrary class/behavior admission or a render/creation gate.; basis: reviewed |
| Is_Force_Sensitive | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Generic_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Impassable_Asteroid | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Interdictor | foc-ignores | application not recorded | — | — | — | SG-CLS-04: no original object-definition handler or game tag consumer exists for this authored legacy name; fresh table/string/symbol checks are negative. This is not an alias for a similarly named supported behavior or field.; DCL-LEGACY; basis: reviewed |
| Is_Ion_Storm | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Marker | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Named_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Nebula | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Sprite | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Stationary_When_Attacking | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Max_Space_Base | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| MaxJiggleDistance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| MoveAttackWhileStopped | todo | application not recorded | — | 7743 | — | No reader. Stopped craft flight versus idle and formation state.; basis: reviewed |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| PathFrameDelay | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Place_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Place_Other_Type_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Planet_Ability_Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Ranking_In_Category | partial | selected live physical ship or craft speakers (apps/viewer/src/battle_audio_events.cpp); resolved loaded space voice types (apps/viewer/src/battle_audio_prepare.cpp); category-admitted space command speakers (src/presentation/audio/sfx.cpp); missing: galactic portrait, stack and hero ordering consumers outside this voice audit, land consumers, logical squadron-root ranking (BA-24 resolves the leading live craft), map-only or other objects outside the loaded physical speaker closure | BA-20, BA-24; BA-20; BA-20 | 4532 | apps/viewer/src/battle_audio_events.cpp; apps/viewer/src/battle_audio_prepare.cpp; src/presentation/audio/sfx.cpp | The shared audio preparation reads resolved type ranking without an element-label gate; BA-20 consumes it for a live category-admitted physical speaker. BA-24 uses the squadron leader craft, so this audit does not claim root-container ranking or galactic ordering.; basis: reviewed |
| Requires_Base_Power | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Secondary_Objective | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Size_Value | foc-ignores | application not recorded | — | — | — | The debug build parses this object-type field, initializes it and copies it, but has no gameplay reader; no space-skirmish eligibility or size rule is driven by it (WPR-81).; WPR-81; basis: reviewed |
| Sort_Order_Adjust | foc-ignores | application not recorded | — | — | — | TCFA-17: debug-build tag-table and whole-image string lookup found no parser or consumer for this authored name; preserve the existing ignored-tag disposition.; DB-NOTAG |
| Space_Full_Stop_Command | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 4532 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| Special_Structures_Land | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Special_Structures_Space | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Spin_Away_On_Death | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Spin_Away_On_Death_Chance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Spin_Away_On_Death_Time | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stealth_Capable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| The_Force | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Use_Special_Submit_Rules | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |
| Walk_Transition | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Template_Data

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Template/@Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Available_In_Skirmish | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Template/Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Can_Be_Only_One | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/CanCellStack | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Template/Combat_Power_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Converted_To_Enemy_Die_Time_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Display_Contained_Hero_Grab_Bars | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Encyclopedia_Good_Against | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Encyclopedia_Vulnerable_To | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Exit_Door_Angle_Degrees | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Exit_Door_Distance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Fire_Category_Restrictions | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Fires_Forward | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Template/Has_Space_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Template/Is_Combustible | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Template/Is_Force_Sensitive | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Template/Is_Generic_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Is_Interdictor | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Is_Named_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Template/MaxJiggleDistance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/PathFrameDelay | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Template/Ranking_In_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Template/Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Ship_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Template/Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Template/Space_Full_Stop_Command | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Spin_Away_On_Death | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Spin_Away_On_Death_Chance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Spin_Away_On_Death_Time | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Stealth_Capable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Template/Use_Special_Submit_Rules | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Walk_Transition | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Template_Ground_Structure

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Bombing_Run_Prevention_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Can_Contain_Heroes_During_Ground_Battle | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Fine_Tune_Occupied_Passability | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Community_Property | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| OverridePassability | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Ownership_Sticks | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Place_At_Every_Specific_Marker_Position | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Requires_Base_Power | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Secondary_Objective | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| SpaceBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Template_GroundBase

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Next_Level_Base | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Prev_Level_Base | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## TIE_Bomber

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| HomeWorldObject/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| HomeWorldObject/Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## TIE_Fighter

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| HomeWorldObject/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| HomeWorldObject/Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| HomeWorldObject/Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## TransportUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Death_Leave_Hulk_Behind | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Good_Against | applied | whole class (src/presentation/ui/hud_shell.cpp) | none recorded | 6215 | src/presentation/ui/hud_shell.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Vulnerable_To | applied | whole class (src/presentation/ui/hud_shell.cpp) | none recorded | 6215 | src/presentation/ui/hud_shell.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| Fires_Forward | partial | loaded space object weapons (src/sim/tactical/combat_fire.cpp); resolved loaded space types (src/units/unit_tables_profiles.cpp); missing: unadmitted and metadata-only types; land and galactic consumers | OW-04, RFL-15, W-09; OW-01, OW-04 | 7652 | src/sim/tactical/combat_fire.cpp; src/units/unit_tables_profiles.cpp | Selected loaded space object weapons retain the resolved flag and use facing-only creation under OW-04, skipping target-point, lead, scatter and cone work. Inheritance alone does not deploy a template, transport or dummy object; land and galactic consumers remain separate.; basis: reviewed |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Named_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ranking_In_Category | partial | selected live physical ship or craft speakers (apps/viewer/src/battle_audio_events.cpp); resolved loaded space voice types (apps/viewer/src/battle_audio_prepare.cpp); category-admitted space command speakers (src/presentation/audio/sfx.cpp); missing: galactic portrait, stack and hero ordering consumers outside this voice audit, land consumers, logical squadron-root ranking (BA-24 resolves the leading live craft), map-only or other objects outside the loaded physical speaker closure | BA-20, BA-24; BA-20; BA-20 | 4532 | apps/viewer/src/battle_audio_events.cpp; apps/viewer/src/battle_audio_prepare.cpp; src/presentation/audio/sfx.cpp | The shared audio preparation reads resolved type ranking without an element-label gate; BA-20 consumes it for a live category-admitted physical speaker. BA-24 uses the squadron leader craft, so this audit does not claim root-container ranking or galactic ordering.; basis: reviewed |
| Space_Full_Stop_Command | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Spin_Away_On_Death | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Spin_Away_On_Death_Chance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Spin_Away_On_Death_Time | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Vehicle_Thief_Inside_Clone | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## UGC_CE_Object

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Beacon_Lifetime_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Death_By_TSW_Replacements | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## UGC_CE_Planets

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| UGC_CE_Planet/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## UnderConstructionShip

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | partial | qualified UNIT_AI, locomotor and selection flags on loaded space bodies (src/skirmish/ai.cpp); missing: other behavior tokens and non-space consumers | TCFA-16, WSU-15, WTA-29 | 1450 | src/skirmish/ai.cpp | The generic loaded space-body path applies the qualified flags independently of XML class spelling; the synthetic class fixture checks inherited and overridden AI inputs. Other behavior dispatch and non-space consumers remain separate.; basis: reviewed |
| CategoryMask | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Property_Flags | partial | loaded tactical object category/property queries (src/script/foc/tactical_ai_bindings.cpp); loaded space target priority candidates (src/units/unit_priority.cpp); selected loaded space type closure (src/units/unit_tables_decode.cpp); resolved masks of eligible loaded space types (src/units/unit_tables_profiles.cpp); missing: distinct runtime-container and logical purchase mask representation, land and galactic consumers outside this source audit, objects and behavior shapes outside the loaded space type closure | EX-56, SG-CLS-03; R-09, SG-CLS-03; SG-CLS-01, SG-CLS-03; SG-CLS-03 | 4532 | src/script/foc/tactical_ai_bindings.cpp; src/units/unit_priority.cpp; src/units/unit_tables_decode.cpp; src/units/unit_tables_profiles.cpp | SG-CLS-03 source audit: the shared space decoder and existing target/query consumers use resolved type data without a mod element-label gate. This qualifies only eligible loaded types, not arbitrary object admission or current/purchase container identity parity.; basis: reviewed |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## Underworld

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| DCUnit/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## UniqueUnit

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Description | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Allow_Opportunity_Fire_When_Idle | foc-ignores | application not recorded | — | — | — | This field is unregistered at the authored scope. It is not an alias or inherited default for the corresponding weapon field. The valid field at its registered scope retains its own consumer and coverage.; debug build: object-definition and hardpoint entry mapping use separate typed tables with no fallback for an unknown key; Allow_Opportunity_Fire_When_Idle is in the hardpoint table only (ET-T060, not ET-T053) (docs/behaviour/walks/mod-loading.md HPA-01).; basis: reviewed |
| Can_Be_Only_One | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CanCellStack | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Combat_Bonus_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Combat_Bonus_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Combat_Bonus_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Combat_Bonus_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Combat_Bonus_Ability/Defense_Bonus_Percentage | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Combat_Bonus_Ability/Stacking_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Combat_Bonus_Ability/Unit_Strength_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Death_Leave_Hulk_Behind | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Destruction_Survivors | partial | space destruction survivors (src/sim/tactical/session_destruction_survivors.cpp); missing: land UniqueUnit | DS-01, DS-02, DS-03, DS-04, DS-05, DS-06, DS-08, DS-11 | 6215 | src/sim/tactical/session_destruction_survivors.cpp | docs/behaviour/destruction-survivors.md DS-11: read for every space body, whatever its class; the rules name no class condition, not checked class by class against the original.; basis: reviewed |
| Disable_Force_Abilities_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Exit_Door_Angle_Degrees | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Exit_Door_Distance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Holster_Disable_Engine_Loops | applied | whole class (apps/viewer/src/battle_audio_events.cpp); whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-25; WLAN-20; WLAN-23, WLAN-25 | — | apps/viewer/src/battle_audio_events.cpp; src/presentation/animation/land_holster.cpp | WLAN-23, WLAN-25: a holster stops the engine loops and the end of a draw lets them play again.; basis: reviewed |
| Holster_Minimum_Drawn_Time_In_Secs | applied | whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-20; WLAN-21, WLAN-22 | — | src/presentation/animation/land_holster.cpp | WLAN-22: a drawn weapon stays out this long after the last decision frame the unit fought.; basis: reviewed |
| Holster_Transition_Time_In_Secs | applied | whole class (src/presentation/animation/land_holster.cpp); whole class (src/presentation/animation/land_holster.cpp) | WLAN-20; WLAN-21, WLAN-23 | — | src/presentation/animation/land_holster.cpp | WLAN-21, WLAN-23: the length of a draw or holster in logical frames, rounded.; basis: reviewed |
| Is_Force_Sensitive | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Interdictor | foc-ignores | application not recorded | — | — | — | SG-CLS-04: no original object-definition handler or game tag consumer exists for this authored legacy name; fresh table/string/symbol checks are negative. This is not an alias for a similarly named supported behavior or field.; DCL-LEGACY; basis: reviewed |
| Is_Sellable | applied | whole class (src/campaign/setup.cpp) | none recorded | — | src/campaign/setup.cpp | Sale permission at galactic production setup (GHUD-S84): Sellable_Never refuses, Sellable_Always overrides the hero and super weapon default. No numbered rule names the tag.; basis: reviewed |
| Is_Stationary_When_Attacking | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| MaxJiggleDistance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Moniker | foc-ignores | application not recorded | — | — | — | SG-CLS-04: no original object-definition handler or game tag consumer exists for this authored legacy name; fresh table/string/symbol checks are negative. This is not an alias for a similarly named supported behavior or field.; DCL-LEGACY; basis: reviewed |
| MoveAttackWhileStopped | todo | application not recorded | — | 7743 | — | No reader. Stopped craft flight versus idle and formation state.; basis: reviewed |
| MP_Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| PathFrameDelay | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Presence_Range | applied | whole class (apps/viewer/src/live_session_presence.cpp); whole class (src/presentation/animation/land_presence.cpp) | WLAN-15, WLAN-19; WLAN-15 | — | apps/viewer/src/live_session_presence.cpp; src/presentation/animation/land_presence.cpp | WLAN-15: an IMPOSING_PRESENCE source reaches the reacting units inside the box of half-width Presence_Range; the land viewer services it (WLAN-19).; basis: reviewed |
| Reserve_Spawned_Units_Tech_0/Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Reserve_Spawned_Units_Tech_0/Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stealth_Capable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unique_Space_Unit | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Use_Special_Submit_Rules | applied | ship (src/sim/tactical/session_tracking.cpp) | AV-24 | — | src/sim/tactical/session_tracking.cpp | In space the type never enters a tracking layer: other units' searches do not see it; its own searches are unchanged. |

## Unit_Abilities_Data

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Berserker_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Berserker_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Berserker_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Berserker_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Berserker_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Berserker_Ability/Berserker_Duration_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Buzz_Droids_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Buzz_Droids_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Buzz_Droids_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Buzz_Droids_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Buzz_Droids_Ability/Activation_Time_In_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Buzz_Droids_Ability/Chase_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Buzz_Droids_Ability/Must_Be_Bought_On_Black_Market | partial | campaign space tactical abilities (src/sim/tactical/abilities.cpp); missing: land and other unqualified consumers | WGEP-145 | 6241 | src/sim/tactical/abilities.cpp | WGEP-145: campaign space uses the authored market identity and owner purchase state; other domains remain open.; basis: auto |
| Buzz_Droids_Ability/Object_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cable_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cable_Ability/Activation_Chance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cable_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cable_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cable_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cable_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cable_Ability/Cable_Length_Fraction | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cable_Ability/Cable_Width | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cable_Ability/Drop_Phase_Duration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cable_Ability/Paralyze_Phase_Duration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cable_Ability/Pull_Phase_Duration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cable_Ability/Terminate_Effect_On_Move_Command | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cluster_Bomb_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cluster_Bomb_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cluster_Bomb_Ability/Bomb_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cluster_Bomb_Ability/Detonation_Time_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Cluster_Bomb_Ability/Number_Of_Bombs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Concentrate_Fire_Attack_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Corrupt_Systems_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Drain_Effect_Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Drain_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Duration_In_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Excluded_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Drain_Life_Ability/Should_Heal | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Energy_Weapon_Attack_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Cloak_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Cloak_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Cloak_Ability/Force_Cloak_Transition_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Confuse_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Confuse_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Confuse_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Confuse_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Confuse_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Confuse_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Confuse_Ability/Confuse_Effect | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Confuse_Ability/Confuse_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Confuse_Ability/Confuse_Time_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Confuse_Ability/Confuse_Travel_Time_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Lightning_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Sight_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Telekinesis_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Telekinesis_Ability/Activation_Chance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Telekinesis_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Telekinesis_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Telekinesis_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Telekinesis_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Telekinesis_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Telekinesis_Ability/Terminate_Effect_On_Move_Command | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Force_Whirlwind_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Grenade_Attack_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Hack_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Hack_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Hack_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Hack_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Hack_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Hack_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Infection_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Infection_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Infection_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Infection_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Infection_Ability/Distance_To_Infect | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Infection_Ability/Duration_Of_Infection | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Infection_Ability/Infection_CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Infection_Ability/Seconds_To_Infect | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Ion_Cannon_Shot_Attack_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Laser_Defense_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Laser_Defense_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Laser_Defense_Ability/Defense_Duration_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Laser_Defense_Ability/Protection_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Leech_Shields_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Maximum_Firepower_Attack_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Personal_Flame_Thrower_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Personal_Flame_Thrower_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Personal_Flame_Thrower_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Personal_Flame_Thrower_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Personal_Flame_Thrower_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Personal_Flame_Thrower_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Personal_Flame_Thrower_Ability/Fire_Time_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Proximity_Mines_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Proximity_Mines_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Proximity_Mines_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Proximity_Mines_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Proximity_Mines_Ability/Activation_Time_In_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Proximity_Mines_Ability/Mine_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Proximity_Mines_Ability/Must_Be_Bought_On_Black_Market | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Proximity_Mines_Ability/Number_Of_Mines | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Proximity_Mines_Ability/Trigger_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Radioactive_Contaminate_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Radioactive_Contaminate_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Radioactive_Contaminate_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Radioactive_Contaminate_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Radioactive_Contaminate_Ability/Contamination_Object_Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Radioactive_Contaminate_Ability/Spray_Time_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Remote_Bomb_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Remote_Bomb_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Remote_Bomb_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Remote_Bomb_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Remote_Bomb_Ability/Bomb_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Repair_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Saber_Throw_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Saber_Throw_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Saber_Throw_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Saber_Throw_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Saber_Throw_Ability/Catch_Dist | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Saber_Throw_Ability/Saber_Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sensor_Jamming_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sensor_Jamming_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Shield_Flare_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stealth_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stealth_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stealth_Ability/Stealth_Transition_Time | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stun_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stun_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stun_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stun_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stun_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stun_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stun_Ability/Stun_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stun_Ability/Stun_Time_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stun_Ability/Stun_Travel_Time_In_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Stun_Ability/Stunned_Effect | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Summon_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Summon_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Summon_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Summon_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Summon_Ability/Creation_Delay_In_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Summon_Ability/Object_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Super_Laser_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Super_Laser_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Super_Laser_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Super_Laser_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Super_Laser_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Super_Laser_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Super_Laser_Ability/Fire_Continuation | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Super_Laser_Ability/Fire_Frame | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Super_Laser_Ability/Firing_Cone | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Super_Laser_Ability/Line_Width | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Tactical_Bribe_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Tractor_Beam_Attack_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Active_By_Default | partial | space REPLENISH_WINGMEN and team requests (src/sim/tactical/session_economy.cpp); space INTERDICT, space SELF_DESTRUCT (src/sim/tactical/session_lifecycle.cpp); missing: domains other than space, every ability kind except INTERDICT and REPLENISH_WINGMEN (FS-51 reaches any kind; an authored use on another kind raises a load note) | FS-51, FS-52; FS-51, WSD-13 | 6244 | src/sim/tactical/session_economy.cpp; src/sim/tactical/session_lifecycle.cpp | Space creation requests authored defaults for the covered kinds; team attachment ordering has the UFS-40 seam.; basis: reviewed |
| Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Ability/Alternate_Name_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Bomb_Countdown_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Effective_Radius | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Expiration_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Friendly_Ability | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Is_Pulsing | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Max_Number_Of_Pulses | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Mod_Flag | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Mod_Multiplier | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Must_Be_Bought_On_Black_Market | partial | campaign space tactical abilities (src/sim/tactical/abilities.cpp); missing: land and other unqualified consumers | WGEP-145 | 6241 | src/sim/tactical/abilities.cpp | WGEP-145: campaign space uses the authored market identity and owner purchase state; other domains remain open.; basis: auto |
| Unit_Ability/Pulse_Frequency_Secs | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Stop_When_Activated | partial | space SELF_DESTRUCT (src/sim/tactical/abilities.cpp); missing: other ability kinds and domains | WSD-02 | 6244 | src/sim/tactical/abilities.cpp | Space SELF_DESTRUCT uses the authored stop flag.; basis: reviewed |
| Unit_Ability/Supports_Autofire | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Vehicle_Thief_Ability/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Vehicle_Thief_Ability/Activation_Chance | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Vehicle_Thief_Ability/Activation_Max_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Vehicle_Thief_Ability/Activation_Min_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Vehicle_Thief_Ability/Activation_Style | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Vehicle_Thief_Ability/Applicable_Unit_Categories | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Vehicle_Thief_Ability/Applicable_Unit_Types | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## UnregognizedObject

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Major_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Be_Neutralized_By_Minor_Heroes | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Combat_Power_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Dummy | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Named_Hero | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Ranking_In_Category | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Alternate_Description_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Unit_Abilities_Data/Unit_Ability/Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | partial | selected registered game-object definitions, including mod element labels (src/data/xml_merge.cpp); missing: consumer-specific list/copy exceptions and types outside the loaded space closure, original registration/completion order and ten-pass admission lifecycle (ML-20/22) | ML-23, SG-CLS-01, SG-CLS-02 | 1431 | src/data/xml_merge.cpp | SG-CLS-02: the shared catalog resolver applies the variant chain and effective overrides without an XML element-label gate. This qualifies inheritance for selected registered definitions, not every authored record or full original parser parity; completion order and consumer-specific exceptions remain explicit.; basis: reviewed |

## UpgradeObject

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Lua_Script | partial | direct-created ordinary space upgrade objects (src/script/foc/tactical_ai.cpp); missing: upgrade scripts requiring APIs or factories outside the admitted capability | SOS-40, SOS-42, SSU-05 | 3802 | src/script/foc/tactical_ai.cpp | Direct-created ordinary space upgrades retain authored attachments. The registry and save reader preserve their full-width Object handles; physical allocations determine independent instance and generation identity. Other upgrade script APIs remain explicit capability gaps.; basis: reviewed |

## Upkeep

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| Template/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Template/Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Vehicle_Lance_Walker

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| DCUnit/@Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| DCUnit/LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| DCUnit/Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## W_Props_Defunct

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Dynamic_Transform_Delay_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Dynamic_Transform_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Yoden_Cin_GroundProp

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Yoden_GroundStructure

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Disable_Force_Abilities_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Has_Land_Evaluator | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Branched_Map_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Lua_Script | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| OverridePassability | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Yoden_Model_Hero

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CanCellStack | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## Yoden_Model_Infantry

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CanCellStack | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Yoden_Model_Vehicle

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Yoden_Moving_Hero

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## Yoden_Moving_Infantry

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: LS.; basis: auto |

## Yoden_Moving_Vehicle

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Can_Indigenous_Unit_Stop | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sensor_Range | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Size_Value | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Variant_Of_Existing_Type | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Walk_Transition | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Yoden_Prop_Desert

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Yoden_Prop_Felucia

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Yoden_Prop_Forest

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Yoden_Prop_Snow

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Yoden_Prop_Swamp

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Yoden_Prop_Temperate

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Yoden_Prop_Urban

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Yoden_Prop_Volcanic

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Editor_Placed | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |

## Yoden_Props_Generic

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## Yoden_Props_Story

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Base_Level_Available | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Dynamic_Transform_Delay_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Dynamic_Transform_Seconds | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Text | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Encyclopedia_Unit_Class | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Property_Flags | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |

## Yoden_SpaceProp

| Tag | Status | Object kinds / missing kinds | Rule IDs | Ticket | Code paths | Note / evidence |
|---|---|---|---|---|---|---|
| @Name | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Behavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| CategoryMask | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: SK.; basis: auto |
| Death_By_TSW_Replacements | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Asteroid_Field | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Decoration | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Discardable | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Impassable_Asteroid | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Ion_Storm | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Is_Nebula | applied | whole class (src/scene/space_population.cpp) | none recorded | 6215 | src/scene/space_population.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
| LandBehavior | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| Sort_Order_Adjust | todo | application not recorded | — | 6215 | — | Coverage backlog; authoring/recognition is not application evidence. Owning lane: MM.; basis: auto |
| SpaceBehavior | applied | whole class (apps/viewer/src/battle_source_local.cpp); whole class (apps/viewer/src/battle_source_replay.cpp); whole class (src/scene/idle_tags.cpp) | FW-24; FW-24; BP-31, R-ROT-01, RO-1 | 6215 | apps/viewer/src/battle_source_local.cpp; apps/viewer/src/battle_source_replay.cpp; src/scene/idle_tags.cpp | consumer-auto: the same tag path is applied for another class; that consumer is copied here and has not been read for this class.; basis: consumer-auto |
