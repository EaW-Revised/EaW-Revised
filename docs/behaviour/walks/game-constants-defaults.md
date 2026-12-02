# Walk: GameConstants values when a tag is absent (space motion)

## Applicability

- Product: Star Wars Empire at War: Forces of Corruption. Question from finding F1 of the
  2026-11-30 hardcode sweep: when a mod's `GameConstants.xml` omits one of the space-motion tags
  that `src/units/unit_motion.cpp` (`motion_scalar`) falls back on, which value does retail use?
- Sources: **debug build** (the FoC debug executable with symbols, read under the clean-room rule
  on the headless research route, 2026-12-01). Evidence IDs EGC-nn are opaque; their map stays
  private.
- Scope: the 25 tags of `motion_scalar`'s fallback table, plus `Tooltip_Delay` (sweep G11) and the
  per-type `Max_Speed` default (cited in [movement](movement.md) WMV-44 / E2675-01).

## Rules

- **WGC-01** (debug build, EGC-01) Loading the game constants first resets every field to a fixed
  initial value, then walks the XML once and writes only the entries it finds. The object's
  constructor runs the same reset, so the constructor value and the reset value are the same.
  Nothing between the reset and the walk, and nothing after it, rewrites the space-motion fields
  in the table below.
- **WGC-02** (debug build, EGC-02) An absent tag therefore keeps its WGC-01 initial value. It is
  not an error: the load neither refuses nor prints a warning for a missing tag (the walk only
  visits entries that exist). An empty value is skipped the same way (LSA-P5); a value of `TBD`
  is skipped with a debug-only warning.
- **WGC-03** (debug build, EGC-03) The getters for `Object_Max_Speed_Multiplier_Space`,
  `Space_Guard_Range`, `Nebula_Ability_Disable_Time` and `Tooltip_Delay` return the stored field
  unchanged, so the initial value is also the value the game uses.
- **WGC-04** (debug build, EGC-04) A new object type starts with `Max_Speed` 0.25 (and
  `Alternate_Max_Speed` 1.0) before its XML is parsed; an omitted `Max_Speed` keeps 0.25. This
  confirms the default WMV-44 already cites.
- **WGC-05** (debug build, EGC-01) `Tooltip_Delay` starts at 500 (milliseconds, an integer
  field). Stock data authors its own value (sweep G11), which overrides it.

## Absent-tag value per tag (WGC-01)

"Ours" is the value `motion_scalar` substitutes today. "Match" means our fallback equals what
retail does with the tag absent.

| Tag | Retail value when absent | Ours | Match |
|---|---|---|---|
| `Object_Max_Speed_Multiplier_Space` | 1.0 | 1.2 | no |
| `Object_Max_Speed_Multiplier_Land` | 1.0 | 1.56 | no |
| `MaxRotationsSpace` | 24 | 24 | yes |
| `XYExpansionDistanceSpace` | 300 | 300 | yes |
| `TurnInPlaceSlowdownCorvette` | 1.0 | 2 | no |
| `TurnInPlaceSlowdownFrigate` | 1.0 | 3 | no |
| `TurnInPlaceSlowdownCapital` | 1.0 | 4 | no |
| `WaitOperatorSpeedCoefficient` | 0.1 | 0.2 | no |
| `WaitOperatorBaseFrameTime` | 100 | 100 | yes |
| `WaitOperatorCostCoefficient` | 1.0 | 0.8 | no |
| `MinObstacleCostSpace` | 5 | 15 | no |
| `CurrentPathCostCoefficientSpace` | 1.0 | 0.66 | no |
| `OccupationRadiusCoefficientSpace` | 1.0 | 1.2 | no |
| `SpacePathFailureDistanceCutoffCoefficient` | 0.25 | 0.25 | yes |
| `SpacePathFailureMaxExpansionsCoefficient` | 2.0 | 1.7 | no |
| `SpacePathFailureRotationExpansionIncrement` | 0.5 | 0.5 | yes |
| `SpacePathFailureForwardExpansionIncrement` | 0.5 | 0.5 | yes |
| `SpacePathfindMaxExpansions` | 3000 (integer) | 3500 | no |
| `SpacePathingTries` | 4 (integer) | 6 | no |
| `SpaceObjectTrackingInterval` | 90 (integer) | 90 | yes |
| `SpaceObjectTrackingTreeCount` | 45 (integer) | 45 | yes |
| `DestinationSearchRadiusIncrementSpace` | 50 | 50 | yes |
| `MovementReevaluationFrameCount` | 10 (integer) | 10 | yes |
| `Space_Guard_Range` | 1000 | 750 | no |
| `Nebula_Ability_Disable_Time` | 5 | 5 | yes |
| `Tooltip_Delay` (not in F1) | 500 ms | Godot 0.5 s (sweep G11) | n/a |
| `Max_Speed` (per type, not in F1) | 0.25 | 0.25 (WMV-44) | yes |

Summary: 11 of the 25 fallbacks match retail's absent-tag value; 14 differ. The 14 that differ
copy the stock `GameConstants.xml` value instead of the reset value, so they only change results
for a mod that omits the tag (stock data authors every one of them).

## Gaps against the remake

- **G-WGC-1** The 14 "no" rows: a mod that omits one of these tags gets the stock value in
  the remake but the WGC-01 value in retail. Fix: make the fallback the WGC-01 value, cite WGC-01,
  and keep the load note (`default_used`). The 11 "yes" rows may stay as they are, citing WGC-01.
- **G-WGC-2** `include/eawr/sim/tactical/motion.hpp`'s hand-built defaults (sweep F2) use guard
  range 750; the WGC-01 value is 1000. Reevaluation 10 matches.
