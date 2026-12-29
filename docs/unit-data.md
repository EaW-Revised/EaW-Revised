# M2 unit tables

FoC space-unit data (legacy EAWR-65). `eawr::units`
(`include/eawr/units/unit_tables.hpp`) turns FoC data for the pinned M2 fleet
([m2-skirmish.md](../plan/phase-2/m2-skirmish.md), the "Pinned unit types" table) into
Q24 tables. Combat, movement, formation, squadron and ability handling, and the hardpoint-state hook,
read these tables; they do not read XML themselves.

## Catalog namespaces

Production identities select the game-object registry, so a same-name nested ability cannot replace its owning upgrade object (WPR-22/51). Variant bases and layer reads stay in the selected registry. The shared unit resolver requires a category at every call:

| Caller | Registry |
|---|---|
| `load_unit`, `load_team`, `load_obstacle`, `load_projectile` | game objects |
| `load_hardpoint` | hardpoints |
| Build-list faction delimiters | factions |
| HUD planet names, unit/build cards and minimap type looks | game objects |
| Viewer audio/effects/debris unit, projectile, prop and particle reads | game objects |
| Viewer audio/effects/debris hardpoint reads | hardpoints |
| Viewer audio faction music, toggles and announcements | factions |
| Viewer attached-particle placements and fog/ship classification | game objects |
| Scene attachment callback | explicit category: hardpoints for attachment IDs, game objects for placements |

Map type enumeration, scene placement, skirmish marker candidates and viewer unit/clone/model lookups also use game objects; viewer faction styling uses factions. Namespace winners retain the existing layer/registry/definition precedence. The untyped XML scanner and value-override tooling retain their global-winner contract and separate resolver cache entries. Owned automatic abilities are read directly from the dispatched `Abilities` blocks, without a global ability-name lookup. The unit-table selector follows [WABL-01/02](behaviour/walks/abilities.md): exact `SubObjectList="Yes"` dispatch, ordinary append and per-block variant replacement; an undispatched empty block preserves inheritance.

All eleven stock Underworld duplicate upgrade names retain their parent identity, price, time and owned ability data. Eight combat upgrades use their authored station menus and prerequisites. `US_Plasma_Cannon_Use_Upgrade` stays disabled while its battlefield modifier is deferred. Extort Cash belongs to `Underworld_Mineral_Extractor`, retains both income modifiers and stays disabled while owned income-multiplier activation is deferred. `Fire_Range_Bonus_Percentage` remains in the catalog owner subtree but its targeting effect remains deferred; the identity regression does not claim range simulation. These existing effects remain tracked in the upgrade effect coverage (legacy EAWR-760).

## Inputs and closure

- The twelve pinned types in the skirmish scope lock table order, then every type they reference in
  first-reference order: squadron craft, SK-23 spawned squadrons, hardpoints, projectiles,
  targeting priority sets. Nothing outside that closure is loaded.
- Game objects and hardpoints come from the P1 catalog (`data::load_catalog`, FoC profile).
  Targeting priority sets (`TargetingPrioritySetFiles.xml` and its includes) and
  `gameconstants.xml` are read with `data::load_document`, the same parser outside the five
  catalog registries. Models are ALO files at `data/art/models/<lower-case name>`, with
  `.alo` added when the name has none.
- `unit_scan --game-root <install> [--report <out.json>] [--notes] [--hardpoints] [--movement] [--all-types] [--combat]` lists
  every loaded unit, its unresolved rows, the notes and the content identity; `--movement`
  adds each unit's movement tags and abilities and the motion table. `--all-types` loads every
  FoC game object that authors `HardPoints` instead of the pinned fleet; `--combat` reports each
  weapon fire frame's distance from orthonormal and whether the combat table validates.

## Value rules

The value rules follow FoC's database parse, read in the debug build
([audit](behaviour/debug-build-audit.md), AU-80 to AU-83). `eawr::data::retail`
(`include/eawr/data/retail_values.hpp`) holds them, so the galactic loaders read values the same
way. The per-type audit of a blank `Space_Layer` and Vader's squadron inheritance (legacy EAWR-2062)
found no per-type exception in FoC: the rules below hold for every object-type tag. M2
single/list selection still differs where this section says so.

- Tags apply in document order, base type first: a variant (`Variant_Of_Existing_Type`) starts
  as a full copy of its base and then applies its own tags (AU-80, AU-83). A single-value tag
  is the catalog's effective value: the last occurrence in the most-derived variant layer that
  authors it. When one layer authors it more than once, the scan adds a note.
- An empty value, or exactly `TBD` (case-sensitive), changes nothing: the earlier or inherited
  value stays (AU-80, AU-81). That holds for single-value tags and for every occurrence of the
  list tags below in the shared retail module. Nested records with child nodes are values even
  when their scalar text is empty. FoC reads object-type files with surrounding whitespace
  trimmed and makes this check before it looks the tag up, so no tag's own parser sees such a
  value (ML-24). `EffectiveObject::single` / `single_text` apply the rule (battle-audio tags,
  `No_Colorization_Color`, `LandBehavior`); readers still on `value()` keep the empty override. M2 `Object::single` still keeps an empty authored override: in stock data 43
  variant tags differ, mostly unit sounds, plus the scenery `Space_Junk_Large_NO_Collision`,
  whose blank `Space_Layer` keeps its base's `StaticObject` in FoC.
- Booleans read true for `1` or for a value whose first letter is Y or T, in either case, and
  false for anything else (AU-82), so a boolean tag never becomes an `Unresolved` row.
  GameConstants scalars read as their engine-table type says (`constant_kinds` in
  `src/units/unit_support.cpp`, checked against `docs/tag-coverage/engine-tags.json`): a float
  takes the leading number, an integer the C integer parse (legacy EAWR-4992), a boolean the first-letter
  rule above, so a typo or text never refuses the table; an empty or `TBD` constant keeps the
  built-in default and leaves a note. Values kept per constant: a float or integer constant keeps what the
  retail parse reads (`abc` reads 0, `1e15` saturates) (legacy EAWR-8608); a boolean constant is true only for `1`
  or a first letter Y or T (so `0.5` and `2` read false, `yes` in a float constant reads 0);
  `Stealth_Detection_Time` outside 0 to 3600 seconds keeps the window edge with a note (DEV-46);
  `Garrisoned_Max_Attack_Distance_Multiplier` and the other land constants keep a negative value as authored
  (the consumers guard it); `Max_Build_Queue` keeps the integer parse (the economy clamps it to its queue
  range); a `TBD` token inside a bounty or damage-to-armour row reads 0 with a note. Still refused: a bounty
  row with the wrong token count or an unknown category, a `Damage_To_Armor_Mod` row of the wrong shape, a
  required constant that no layer authors, and (consumer side) a land speed multiplier of 0 or less at the
  land start.
- The skirmish start's match defaults, fog and faction values and the battle scorer's
  `Create_Team`, `Max_Squad_Size` and `Build_Cost_Credits` read by the same rules (legacy EAWR-8608):
  an odd value never refuses the start or the battle.
- List tags differ by tag (AU-82, corrected by ML-26). `Squadron_Units` retains every occurrence
  in order, and a variant's effective occurrences replace its inherited members; an omitted
  or placeholder-only variant inherits the base. The shared retail module and M2 squadron loader
  apply this rule. `Starting_Spawned_Units_Tech_0` and `Reserve_Spawned_Units_Tech_0` append with
  every occurrence, also onto a list a variant inherits; each spawned-unit occurrence reads only
  its first type and count pair, and further
  pairs are noted. `Squadron_Offsets` and `Fire_Inaccuracy_Distance` append in a base type, but
  in a variant each occurrence replaces the list, so only the variant's last occurrence stays.
  For other lists, M2 `Object::list` keeps every occurrence from the most-derived layer that authors
  the tag; a base layer that also authors it is noted, not merged. Vader's authored squadron
  replaces seven inherited fighters with its prototype and six escorts under ML-26.
  Other list-shaped tags (`Company_Units`,
  `Faction_Anim_Subindex`) also use the most-derived layer (unverified against the debug build).
  The string lists `Behavior` and `SpaceBehavior` append in a base type, and each occurrence in
  a variant replaces the list (ML-27). No stock variant authors either twice. The catalog keeps the authored
  nodes and their locations. Resolution and layered single-value reads use a separate list for repeated
  base tags, rebuilt after overrides using the final parent. ML-24 single-value reads skip blank and `TBD`
  entries. Raw `value()` can still return a trailing placeholder. `LandBehavior` follows by analogy.
  Repeated names keep their order. How the original handles a name listed twice remains open (UFS-04).
- List values split on commas and whitespace; `CategoryMask` also splits on `|`.
  A float tag read through `Object::fixed` takes the retail parse (AU-82, LSL-P1): the leading
  number counts, trailing text is ignored, text with no number reads 0 and a magnitude beyond Q24
  saturates; each such coercion (other than one trailing C float suffix, `0.8f`) leaves a note, never an
  `Unresolved` row. An authored empty or `TBD` value on a required float tag is a note and the value
  stays unset; a required tag that no layer authors is still the required-tag row. The nested ability
  and hardpoint blocks read through the same helper (`real`); a 3D vector tag (`Turret_Rest_Angle`,
  `Space_Obstacle_Offset`) reads its first three entries one by one (a missing entry stays zero, an extra
  one is ignored, both noted; LSL-12), and the integer tags (`Max_Squad_Size`, `Weapon_Index`, `Number_Of_Bombs`, every
  `Stacking_Category`) take the retail integer parse, so `1.5` reads 1 (`docs/research/xml-value-leniency.md`). A
  laser-defence radius or corrupt-systems range the ability table cannot hold (negative, above the combat distance bound, a
  zero radius, a minimum above the maximum) is kept at the nearest edge it can with a note, so the type still loads (DEV-48).
  `Tactical_Build_Time_Seconds` is an integer tag in the original (LSA-P1): `12.5` builds in 12 seconds
  (`Object::whole`, space production rows and land company rows alike); a negative value keeps its sign and the economy
  bounds it with a note (DEV-49).
  `retail::leading_number` does the same for the galactic loaders, which report the trailing text as a
  diagnostic.
- Ability types are upper-cased; `authored_type` keeps the spelling
  (`power_to_weapons` on the Acclamator). Station `Abilities` sub-objects (income, radar)
  are listed as `inactive_abilities` (SK-31).
- A craft's object weapon (`Projectile_Types`) has one recharge time,
  `Projectile_Fire_Recharge_Seconds`, which is stored as both its minimum and its maximum.
- Spawners load starting and reserve lists for tech 0 through 5. For a campaign
  owner, each list independently selects the first nonempty tier at or below internal
  tech (WGT-58/59); skirmish also builds tier profiles.
- A field that a row requires but the data lacks, or a reference that does not resolve,
  becomes an `Unresolved` row. It never becomes a default value.

## Priority sets

Priority-set loading reads the whole `Priority_Set` and gives the R-09 lookup
([space targeting](behaviour/space-targeting.md)) as `units::attack_priority` and
`units::hard_point_priority`. The rules were checked against the FoC debug build.

- `CategoryMask` and `Property_Flags` (split on `|`, commas and whitespace) and the set's
  `Category_Exclusions` and `Property_Exclusions` become bits from the dynamic enum files
  `data/xml/enum/GameObjectCategoryType.xml` and `GameObjectPropertiesType.xml` (`0x`
  hexadecimal or decimal values, names without case). An unknown name is an `Unresolved` row.
- An `Attack_Priorities` name is a category if the category enum knows it, else a property if
  the property enum knows it, else an exact object type. The FoC space sets use only
  categories; the ground sets also use properties (`Turret`, `TacticalStructure`) and types.
- `Hard_Point_Priorities` and `Hard_Point_Exclusions` use FoC's priority-set hardpoint names
  (`Engine`, `Shield_Generator`, `Weapon_Laser`, ...: the `HARD_POINT_` type names without the
  prefix), without case. An unknown name is an `Unresolved` row and is dropped.
- Scoring a candidate type, lower wins. An entry naming the exact type returns its weight at
  once, before any exclusion. Otherwise the score starts at `unlisted_priority` (above every
  weight), a matching category entry lowers it to its weight, and a matching property entry
  replaces it the first time and lowers it after that (FoC's order, kept on purpose). Then a
  `Unit_Exclusions` type, a category exclusion (unless a property entry matched) or a
  property exclusion gives no priority (`nullopt`).
- A hardpoint's priority is its 1-based position in `Hard_Point_Priorities`; a hardpoint not
  listed there but in `Hard_Point_Exclusions` has none; any other ranks `unlisted_priority`.
- Every FoC space set excludes the `NotOpportunityTarget` property and the four
  `Destroyable_Asteroid_*` types. No M2 fleet type has `NotOpportunityTarget`.

The parent-side rules of R-09 belong to weapon targeting. `units::combat_table`
resolves each set a type uses against every station, ship and craft of the tables with
`attack_priority`; a parent without a set scores every candidate 1.0. The runtime override and
the parent's attack category restrictions are not loaded.

## Combat table

`units::combat_table` ([space weapon fire](behaviour/space-weapon-fire.md)) gives every
station, ship and craft a profile keyed by its TED type CRC: its `CategoryMask` bits, its
`Targeting_Max_Attack_Distance` (the last authored value, as every single-value tag), its weapon
hardpoints in `HardPoints` order and then its object weapon, its target bones and the position of
every hardpoint whose attachment bone resolved. Points are bone positions times `Scale_Factor`,
turned by FoC's +90 degree model turn, (x, y, z) to (-y, x, z) (R-ROT-01). A
weapon's recharge bounds are `trunc(100 x seconds)`, its pulse delay `trunc(30 x seconds)` frames
(the Q24 rounding of the decimal does not lose a frame: 0.2 s is 6 frames),
its pulse count at least 1, its `Fire_Category_Restrictions` category bits; fire bones fall back
to the attachment bone. The weapon also carries that bone's bind-frame x, y and z axes, each
turned like a point and normalized, which orient its cone (space-weapon-fire W-07). `Allow_Opportunity_Fire_When_Idle` and `_When_Targeting` default to yes,
as in FoC's hardpoint data. The object weapon (`Projectile_Types`) ranges by
`Targeting_Max_Attack_Distance`. When the unit authors `Fires_Forward` no, its cone is its
`Turret_Rotate_Extent_Degrees` (yaw) and `Turret_Elevate_Extent_Degrees` (pitch) about the unit's
own facing (space-weapon-fire W-09). Ordinary hardpoint turrets use their authored mechanical
frames and committed poses ([hardpoint turrets](behaviour/hardpoint-turrets.md) HPT-01..08);
object-level turrets retain their separate UA-05 rules. Shared type footprints supply the soft
coordinate radius (WWP-21). The effective inherited `Fire_Min_Range_Distance` defaults to zero
and retains its signed value without scaling or clamping. It independently gates planar
pre-lead aim distance from the fire-bone midpoint on every space hardpoint firing attempt,
including manual fire; target-radius padding extends only the upper bound (WWP-20).

With [space damage](behaviour/space-damage.md) handling each weapon whose projectile has a
`Max_Speed` carries a shot: the projectile's damage, speed and shield/hitpoint flags, the damage
type (the hardpoint's `Damage_Type`, else the projectile's, else `Damage_Default`), its travel
(a hardpoint's `Fire_Range_Distance`, else the projectile's `Projectile_Max_Flight_Distance`) and
the `Fire_Inaccuracy_Distance` rows as category bits. With the combat fidelity changes each weapon hardpoint also
carries its AI combat power: its projectile's `AI_Combat_Power` over the sum of the type's weapon
hardpoints' projectiles', times the type's `AI_Combat_Power` (zero without them), which weighs
the directions a ship turns toward ([space weapon fire A-06](behaviour/space-weapon-fire.md#attack-orders)). Each type carries the box of its model's
collidable meshes (each mesh's bounds placed by its bone's bind frame, then scaled and turned like
the points) and of each hardpoint's attached model
([space damage](behaviour/space-damage.md) DG-41); a type with neither gives none.

## Content errors (legacy EAWR-4589)

FoC loads a game with a bad object in it. Ours follows suit where it can: `combat_table` takes a
`ContentErrors` policy. `strict` (the default, used by our CI, `unit_scan` and the tests) refuses the whole table on
the first unit type that fails. `skip_object` (the viewer's live and replay sessions) leaves that type out of the
table, appends a diagnostic to the caller's `skipped` list (`skipped unit type '<id>': <reason>`; the viewer prints
each to the log as `EAWR live session content: ...`) and builds the rest.
A value FoC accepts is never an error in either mode (ion stun reductions: IS-10 in
[space damage](behaviour/space-damage.md)); a magnitude beyond the saturation limit (+-1024) is clamped there, with a warning in a
`skip_object` load and silently in a `strict` one.

**AG-11 (project policy, retail handling of these invalid profiles is unknown):** a live or recorded start omits
placements of rejected types and emits a class C `EAWR-LOAD-0450` note carrying the former diagnostic.
A rejected squadron container or craft omits the whole squadron placement. Surviving entity IDs and the allocator
boundary stay intact; garrison registrations and templates lose the removed placements. A carried placement
with a rejected nested rider is omitted as a whole. Garrison template and arrival omissions emit placement notes;
empty garrison bindings and registrations are derived references repaired after the noted placement removals. Actual spawner entries
(including reserves and owner-specific selections) and the start's launch metadata omit rejected types and teams
whose craft was rejected. Rejected types retain their original diagnostics in `EAWR-LOAD-0451` skipped-object notes.
The viewer publishes these through the session load-note sink; the headless runner prints them. This is a load-time
policy and adds no tick work. Build menus drop skipped types, and the skip set, including dependent teams, joins
the match identity (`skipped-types` domain), so peers and
replays with another skip set refuse each other. `ability_table` follows the same rule per type (legacy EAWR-4666): each type is checked with
`validate_ability_profile`, so one bad ability entry skips that type and not the whole table. The other tables (durability, motion) and
the whole-table `validate_combat` are still all-or-nothing; the Republic at War scan (legacy EAWR-4589) lists what they refuse.


**AG-12 (project policy, retail handling of these representation failures is unknown):** power sums and launch
products saturate at fixed storage bounds (`EAWR-LOAD-0250`); the final ability and weapon ratings clamp to their
consumer's supported nonnegative range (`EAWR-LOAD-0252`). Arithmetic notes retain the former diagnostic;
aggregate authored/effective values are represented as Q24 raw expressions and values. Starting totals and launch
metadata use the same saturating arithmetic and carry diagnostic notes outside replay bytes.

**Weapon values the combat table cannot hold (DEV-47) (legacy EAWR-8608):** the original range-checks no weapon recharge, pulse
delay, range or cone angle. In lenient content a negative timing reads 0 and one above the table limit (3600 s) stays at the
limit (SKP-03); a negative or over-wide cone drops that weapon (SKP-16). A range or cone that is the saturated read of a number
beyond Q24 is kept at the combat distance bound or 720 degrees, as is every other copy of a reach (attack distance, shot
travel, ability reach, rocket flight distance). Each kept edge writes an `EAWR-LOAD-0253` note (tag, authored raw value,
effective raw value). Craft, squadron and hangar rows outside what the squadron table accepts are kept at the nearest edge
with an `EAWR-LOAD-0161` note (DEV-50).

When distinct loaded unit definitions share a name CRC, the earliest registry/file definition wins, with input
order breaking equal source ordinals. `EAWR-LOAD-0251` identifies the omitted name and retained name. Combat
profiles, footprints, retaliation teams, AI types and priority rows, ability profiles/ratings, motion, durability,
sensors and starting unit lookups all use that same winner across unit kinds. Losing rows cannot supply a
profile just because the winning definition does not have that kind of profile. These are load-time choices;
the simulation retains its partitioned execution and its validators.

## Damage rules

`units::durability_table` binds the damage rules: the shield recharge interval in frames,
the `Depleted_Shield_*` values, the `Diminishing_Firepower` pairs (a list constant: the scan keeps
its text) and the `Damage_To_Armor_Mod` rows of the fleet's types, indexed by
`units::damage_type_index` (lower-case names, sorted); a pair without a row is 1. A type with the
`SHIELDED` behaviour gets `Shield_Points` and `Shield_Refresh_Rate`; every type gets its
`Armor_Type` and `Shield_Armor_Type` indices. With the combat fidelity changes it also binds the energy recharge interval
(`EnergyRechargeIntervalInSecs`, 150 frames) and `EnergyToShieldExchangeRate`, a type with the
`POWERED` behaviour gets `Energy_Capacity` and `Energy_Refresh_Rate`, and the combat table gives an
object weapon its projectile's `Projectile_Energy_Per_Shot` ([space damage](behaviour/space-damage.md#energy-pool)).

## Ability table

`units::ability_table(tables, humans)` binds the unit abilities (space ability handling,
[space abilities](behaviour/space-abilities.md) AB-01 to AB-04): per type with a modelled ability
(the kinds of AB-02, AB-03 and [the ability walk](behaviour/walks/abilities.md), including `HUNT`
and the Y-wing team's `ION_CANNON_SHOT`) its `Expiration_Seconds` and `Recharge_Seconds` truncated
to frames, `Supports_Autofire` and the ten `Mod_Multiplier` kinds of AB-26 to AB-29 (1 when not
authored; a type keeps every ability it authors, one per kind, (legacy EAWR-4666); a kind authored twice keeps its last entry, because FoC fills one object slot per kind in authored order (debug build), and the load warns), and whether it runs `ObjectScript_PowerToShields` with `DEFEND` (AB-41). Squadron
types are skipped (their craft's data acts, AB-15), except a team container's own ion shot and
buzz droids. A kind the table does not model is skipped, and so is an ability that authors any
`Mod_Multiplier` name outside those ten or a nested handler it needs but lacks; the skip is
silent, not a load failure (AB-26). Names match without regard to case. `humans` are the human players of the session. `skirmish::session_content`
builds it with the lobby's human slots.

## Hardpoint positions in Q24

A `BonePoint` is the translation of a bone's bind frame in the owner model's asset space,
in asset units, before the unit's `Scale_Factor`. With the combat fidelity changes it also keeps the same frame's
three rotation columns (its x, y and z axes, unscaled and unnormalized), encoded after the
attached-model flag as an optional of three vectors:

1. Each of the bone's twelve stored binary32 transform values converts exactly to Q24 with
   `scene::fixed_from_binary32` (round once, nearest-even). Stored value `4r + c` becomes
   row `r`, column `c` of a `Mat3x4`; column 3 is the translation.
2. The bind frame is `compose(parent bind frame, local)` from the root to the bone, using
   `sim::math::compose` (exact widened sums, one rounding per component).
3. Bone names match ASCII case-insensitively; the first bone in model order wins. A fire
   bone the hull lacks is looked up in the hardpoint's `Model_To_Attach` and placed
   through the attachment bone's frame. The FoC fleet does not need this: every bone it
   names is in the hull model.

Corvette and fighter weapon hardpoints name no `Attachment_Bone`. Their position is the
fire bone. Against a double-precision composition of the same stored values, the worst
translation difference over the fleet's 328 bones is 2.1e-6 asset units.

## Sensor ranges

`units::sensor_range(type)` (squadron fog reveal, [space visibility](behaviour/space-visibility.md) V-01, V-03)
is the range `skirmish::sensor_table` binds. A type reveals only with `REVEAL` in its
effective `Behavior` or `SpaceBehavior` list (`UnitType::reveal`), and then with its own
`Space_FOW_Reveal_Range`. A squadron reveals through its team container: `team_type` is its
`Create_Team_Type`, `Team` when absent, resolved through the catalog like any object (not
added to the unit list), and `team_reveal_range` is that container's
`Space_FOW_Reveal_Range` when the container has `REVEAL`. Both fields are in the identity.

## Durability table

`units::durability_table(tables)` gives the tactical session its durability content
([space hardpoints](behaviour/space-hardpoints.md)). It has one profile per station, ship and
craft with a `Tactical_Health`; squadrons have none. Profiles are keyed by the TED
object-type CRC of the type name (`assets::object_type_crc`), the type IDs the skirmish start
uses, and sorted by it.

- Hull and every destroyable hardpoint's `Health` are multiplied by
  `Object_Max_Health_Multiplier_Space` (one Q24 rounding). Other hardpoints have zero health.
- A hardpoint's role follows its `Type`: the four weapon types are weapons; engine, shield
  generator, fighter bay and enable-special-ability map to their own role; the rest are other.
- `Repair_Amount_Per_Frame` and `Repair_Cost_Per_Frame` pass through with zero when absent.
  `Should_Be_Destroyed_When_All_Hardpoints_Destroyed` defaults to yes when absent; an authored
  boolean overrides it (IS-05, IS-06).
- The rules are `Hull_Vs_Hard_Points_Health_Constraint`, `Engines_Disabled_Speed_Modifier`
  and `Health_Low_Percent_Threshold`.
- It fails when one of those four scalars is missing, a destroyable hardpoint has no `Health`,
  two types share a type ID or `validate_durability` rejects the result.

## Motion table

`units::motion_table(tables)` gives the tactical session its movement content
([space movement](behaviour/space-movement.md) MV-01). It has one profile per ship with a
`Max_Speed` and a `Max_Rate_Of_Turn`, keyed like the durability table. The loader gives a ship or
craft with a space locomotor the type defaults 0.25 and 2.3 for the ones it omits; a type without a
locomotor that omits one (a pad, a marker) has no profile. Stations do not move;
craft fly with the squadron locomotor and have no profile.

- `Max_Speed`, `OverrideAcceleration`, `OverrideDeceleration` and `Max_Rate_Of_Turn` (degrees
  per frame) are multiplied by `Object_Max_Speed_Multiplier_Space` (one Q24 rounding). A
  missing acceleration or deceleration is the multiplied maximum speed.
- `Max_Rate_Of_Roll` (degrees per frame, multiplied the same way) and `Bank_Turn_Angle`
  (degrees) set the banking in turns (ship turn banking and sway, space-movement BK-01). A type without them keeps
  the engine's defaults, 2 and 70.
- The turn-in-place slowdown is `TurnInPlaceSlowdownCorvette`, `-Frigate` or `-Capital` by
  `Space_Layer` (`Capital` and `SuperCapital` take the capital value), 1 for any other layer.
- The rules are 360 / `MaxRotationsSpace` (the arc step in degrees) and
  `XYExpansionDistanceSpace`.
- It fails when one of those six scalars is missing, two types share a type ID or
  `validate_motion` rejects the result.
- `MovementReevaluationFrameCount` and `Space_Guard_Range` set the rules' approach re-check interval and guard range ([space orders](behaviour/space-orders.md) OR-06, OR-14).

With the path finder's constants loaded (`WaitOperatorSpeedCoefficient`,
`WaitOperatorBaseFrameTime`, `WaitOperatorCostCoefficient`, `MinObstacleCostSpace`,
`CurrentPathCostCoefficientSpace`, `OccupationRadiusCoefficientSpace`, the four
`SpacePathFailure*` values, `SpacePathfindMaxExpansions`, `SpacePathingTries`,
`SpaceObjectTrackingInterval`, `SpaceObjectTrackingTreeCount` and, with blocked-destination clipping,
`DestinationSearchRadiusIncrementSpace`) the table also carries the
avoidance rules and one footprint per ship, station and pinned map object with a
`Space_Layer` of `Capital`, `Frigate`, `Corvette`, `StaticObject` or `SuperCapital`
([space movement](behaviour/space-movement.md) AV-05):

- The hard half extents are `Custom_Hard_XExtent` and `Custom_Hard_YExtent` when both are
  positive; otherwise, per axis, the positive custom value or the model's collision half
  extent, times `Scale_Factor`. The collision box is the union of the model's collidable
  meshes' bounds (the ALO mesh flag), each moved into the bind pose by its bone's frame (the
  centre transformed, each half extent the absolute row sums of the frame), and of each
  hardpoint's attached model (all its meshes, at its bone); with neither, the box is Â±1.
- The soft radius is `Custom_Soft_Footprint_Radius`, else `Space_Obstacle_Radius`, else the
  larger collision half extent, times `Scale_Factor`.
- A type with `SPACE_OBSTACLE` in `Behavior` or `SpaceBehavior` is an obstacle: tracked from
  spawn as a square of its soft radius.
- The pinned map objects (`pinned_m2_obstacles`: `Skirmish_Merchant_Dock`,
  `N_Gravity_Well_Station`, `Defense_Satellite_Laser_Pad`, `Mineral_Extractor_Pad`,
  `Orbital_Resource_Container`) load only these fields, in `UnitTables::obstacles`.

When footprint type CRCs collide, the earliest global definition wins; map-only
obstacles sort after global definitions, with map order breaking ties. The losing
definition produces a load note and consumers use the same winner.

The combat table's type geometry also carries the single-axis form the targeting range tests read
([space weapon fire](behaviour/space-weapon-fire.md) A-07): a missing custom value takes the box's
other axis, so a model-box ship's hard X is its length half (Nebulon-B 109.95) and its hard Y its beam
half (23.48).

On the FoC data (pair form, half extents X by Y, then the radius): Corellian corvette 17.76 Ã— 41.82
(41.82), Tartan cruiser 23.75 Ã— 49.93 (49.93), Nebulon-B 23.48 Ã— 109.95 (109.95), Acclamator
83.05 Ã— 148.38 (148.38); obstacle radii: the Rebel and Empire star bases 300 and 250,
`Mineral_Extractor_Pad` 206.25, `Defense_Satellite_Laser_Pad` 100, `N_Gravity_Well_Station`
500, `Skirmish_Merchant_Dock` 414.91 (its model box Ã— 1.75). `Orbital_Resource_Container` has
no `Space_Layer` and gets no footprint.

## Content identity

`content_identity(tables)` is SHA-256 over `canonical_encoding(tables)`. The encoding
starts with the length-framed text `eawr-unit-tables-v8` (v8 makes model-box presence and collision-mesh pose visibility explicit flags; v7 adds independent hazard flags, ordered general and space behavior lists, service opt-ins and raw obstacle offsets; v6 adds production limits, prerequisites, next-level types and automatic upgrade bonuses; v5 predates those fields, v4 predates station purchasing, v3 predates fighter simulation, v2 predates formation and avoidance, and v1 predates priority-set exclusions and properties). It
then writes every unit (with its avoidance footprint fields after its inactive abilities), the
pinned map obstacles (ID, XML type, `Space_Layer`, `Scale_Factor`, model path, footprint
fields), projectile, priority set, category and property enum value, combat scalar and
damage/armor row in table order, with each struct's fields in declaration order (an enum
class is its uint32 value):

- Texts are a uint32 byte length followed by the bytes.
- Counts and indices are uint32. Q24 values are their int64 raw value. All integers are
  little-endian.
- An optional is a 0 byte when absent, or a 1 byte followed by the value.

When capture types are loaded, or land build pads are loaded, a trailing `PADS-v1` extension binds the selected
AI build multiplier, sorted authored neutral faction IDs, and each unit's capture and living-projectile flags, radius/time, construction result
and attachment position. Tables without capture points or land build pads retain the previous encoding.
Land tables that emit this extension also bind each type's prebuilt-respect flag in `land-pad-prebuilt-v1`.

When any station has a nonzero `Base_Level`, a following `ai-station-levels-v1`
extension writes the unit count and each unit's ID text and uint32 base level in table
order (SAE-02). Tables whose base levels are all zero retain their earlier encoding.

When any type authors `Is_Special_Weapon_In_Space`, a `special-weapon-in-space-v1`
extension writes the unit count and each unit's ID text and flag byte in table order,
just before the nested special-ability extension. The tactical AI's `Is_Hero` reads this
flag (WTA-36). FoC's pinned M2 tables load the space-mode Ion Cannon and Hypervelocity
Gun, which author it, so their identity includes this extension.

Tables load for a battle domain (`LoadInput.domain`, default space; BF-2). One selector
(`include/eawr/units/domain_tags.hpp`) maps a stem to the domain's XML spelling: the reveal range
(`Space_FOW_Reveal_Range` / `Land_FOW_Reveal_Range`), the layer (`Space_Layer`; land authors none), the
speed and health constants (`Object_Max_*_Multiplier_Space` / `_Land`) and the always-on activation
style (`Space_Automatic` / `Ground_Automatic`). A land table ends its encoding with a
`land-domain-variants-v1` record holding the domain; a space table writes nothing, so its identity is
unchanged.
A table that holds lookup-only script-named types (SSU-09) writes a `script-named-types-v1` record before it, listing
their sorted ids; a table without any writes nothing.

Unresolved rows, notes, input files, source layers and host paths are not encoded.
Relocating an install, or editing a tag the tables do not read, leaves the identity
unchanged. Any loaded value, bone position or missing field changes it. M2 replays put
this value in the replay header's `content_identity`. The existing synthetic replay
fixtures keep their own identities, so their hashes do not change.

## FoC fleet result

The pad identity extension also binds noncapture obstacles' capture and construction
opt-outs when present. Stock obstacles use the defaults, so their additional flag
reads leave the stock identity unchanged.

The FoC profile retains its 17-type fleet prefix (12 pinned types and five craft),
then loads the transitive production closure: every buildable type and
`Next_Level_Base`, including both factions' station levels 1 through 5. The
content pin is generated in `tests/skirmish/fixtures/m2-start.eawr-replay` and
`unit_tables_contracts` compares its header identity against a fresh data load.
Use the replay pin tools to move it; do not hand-edit an identity. The GOG and
disc editions have a stored identity of their own (UDI-01 below). Projectiles,
priority sets, damage rows and modelled abilities expand with that closure.
Dummy upgrade objects carry production and automatic ability data without a
ship hull or model. `MP_Default_Start_Tech_Level` and
`MP_Default_Max_Tech_Level` join the multiplayer economy scalars.
The production closure also retains live capture points, offered construction types
and their completed structures. The two repair satellites omit
`Space_FOW_Reveal_Range`; their sensor defaults remain unverified. These two
missing-data diagnostics remain visible. Upgrade objects bypass the ship-body
loader and gain no required ship-field diagnostics.
The duplicate-tag notes are
pinned in `tests/units`. Retail keeps the last occurrence of each of these single-value tags as well (AU-80, re-read for these tags as IS-01 to IS-04), so none of them changes a value:

- `Corellian_Corvette` and `Tartan_Patrol_Cruiser` author `Targeting_Max_Attack_Distance`
  twice (2000, then 800).
- They also author `Space_FOW_Reveal_Range` twice: the Corellian 1200 then 1000, the Tartan
  1200 twice.
- `HP_Empire_Station_One_01` authors `Fire_Bone_B` three times.
- `Darth_Vader_TIE_Fighter_Container`, the base of the Y-wing squadron's container, authors
  `Space_FOW_Reveal_Range` twice (800, then 1000).

| ID | Rule | Evidence |
|---|---|---|
| UDI-01 | Three editions, two stored identities of the unit tables: the Steam files give the one in `m2-start.eawr-replay`, the GOG and disc files both give the one in `units-identity-gog-disc.txt`. `unit_tables_installed_contracts` accepts either value, whatever folder it reads, so a GOG or disc game with Steam's added files counts as Steam. | Read from the player's files of all three editions: Steam's later `Patch2.meg` changes unit values, and GOG and disc lack it. The values are ours (a digest of the loaded tables), not retail data. |

Renewing the GOG and disc value needs the files of one of these editions:
`regenerate_local_replay_pins.py --program <sim_headless> --older-game-root <folder> --out <folder> --apply`. Without them
leave it as it is. The test compares only the edition it is given, so a stale value fails nowhere else, and the next
person with such files renews it.

Schema check (FoC space-unit data prep note, the schema-loader review): of the tags the loader reads, the pinned
schema marks only `Fire_Inaccuracy_Distance` on game objects and `Priority_Set`/`@Name` in
priority-set files as unknown. The fleet data uses both. The loader reads raw tags, so no
schema change is adopted here.

The ability-mode weapon work (legacy EAWR-7940) adds an optional `ABILITY-MODE-WEAPON-v1` record inside each weapon hardpoint's encoding, after the
`FULL-SALVO-DELAY-v1` record and before the charged-projectile record. It is written only when a hardpoint authors a
`Defend_Mode_Weapon_Delay_Multiplier`, `Turbo_Mode_Weapon_Delay_Multiplier` or
`Power_To_Weapons_Mode_Weapon_Delay_Multiplier`, or a `Fire_When_In_Defend_Mode`, `Fire_When_In_Turbo_Mode` or
`Fire_When_In_Power_To_Weapons_Mode` of no; a hardpoint without any keeps its earlier bytes. The record holds the
three optional multipliers (each an optional Q24 value), then the three fire flags as one byte each. The S-15, S-28,
S-51 and M2 replay fixtures were regenerated by two identical pool generations; only their content-identity bytes
(and the tick-zero hash derived from them) moved.

G3/G6 adds an optional `pad-lifecycle-v1` identity extension for the authored
`Destroy_When_Child_Dies`, `Minimum_Time_Before_Pad_Can_Build_Again` and
`Tactical_Respawn_Time_In_Secs` inputs (WBP-27..29 and WHZ-52). Two independent
generations updated M2 and the S-15, S-28 and S-51 replay fixtures identically;
only their content-identity bytes changed. The independent M2 setup decoder
computes the resulting tick-zero hash. The lifecycle state uses PADS version 2
for cooldown starts and pending due-frame batches, as specified in
[the replay format](replay-format.md).

## Land companies L2a (legacy EAWR-1450)

A table loaded with the land battle domain decodes every `*Company` object it is asked for into
`UnitTables::land_companies` (include/eawr/units/land_companies.hpp), in first-reference order. A space
load never reads them and its content identity is unchanged: the `land-companies-v1` record trails the
encoding only when a land load produced profiles. The profile keeps:

- the ordered `Company_Units` members, repeats kept (LC-01, LC-04). With no member list the company is a
  direct object and its one member is the company object. Each member carries its object kind
  (infantry, vehicle, hero, structure, other: from the authored class, hero flags and `MovementClass`,
  never from name lists), its first authored `*_LOCOMOTOR` behaviour as the per-member locomotor class,
  `Create_Team`, hero flags, `Unique_Ground_Unit` and `Max_Speed`;
- `Max_Squad_Size`, a whole number of at least 1 or refused, and left absent when unauthored;
- the team type (`Create_Team_Type` on the company, else on the first member) resolved with its
  `Max_Speed` as the team speed source (LC-06). An unauthored type is the generic team fallback and stays
  empty in the profile.

A member, team type or size that does not resolve leaves an unresolved row and the company out of the
table. `plan_land_company` expands a profile to its ordered members with the source company and groups the
created members into squads of at most `Max_Squad_Size` (LC-02, LC-03). A `created` mask marks failed
members; the survivors keep their order and regroup among themselves (LC-01). When a team forms but the
size is unauthored the plan holds one squad and reports `squad_size_authored = false`; retail's value for
that case is not established. `land_kind_route` is the LC-05 dispatch row per object kind. Tactical
creation, placement (LC-13, LC-43) and movement are later work.

### Land combat rows (LS shoot PR 1)

A land table also loads each company member (the company pulls its members in) and each damageable static
map object as a `UnitType` through `load_land_body`. A ground class, a movement class, or an object that
authors `Land_Model_Name` and no `Space_Model_Name` takes this route; the domain selector names the model
tag (`DomainTag::model_name`: `Space_Model_Name` / `Land_Model_Name`). The body reads, all optional, the
rows a land object authors on itself: `Tactical_Health` (a non-positive value leaves no durability row),
`Shield_Points`, `Armor_Type`, `Shield_Armor_Type`, `Damage_Type`; `Projectile_Types` (first kept),
`Projectile_Damage` (a positive value replaces the projectile row's damage), the recharge, pulse count and
pulse delay, `Targeting_Fire_Inaccuracy`, the cone and muzzle rows; `Targeting_Priority_Set`, the max/min
attack distance, stickiness, the three chase ranges and `Ranged_Target_Z_Adjust`; `Collidable_By_Projectile_Living`
and `_Dead`; the footprint and model collision; and the death presentation rows (`Death_Clone`,
`Death_Fade_Time`, `Death_Persistence_Duration`). Projectile rows load by name like the space ones. No
hardpoints or turret poses are read for land. Pad types and construction children read production rows, and
land unit types read authored income abilities. The land table encoding ends with a
`land-combat-rows-v2` record for the rows the core unit encoding lacks; space tables write nothing.
What a company's own row or its container's row places (the squad's mines, WLAB-70) goes in a
`land-company-payload-v1` record, written only when some company row holds such a payload.

`build_land_bindings` turns the loaded rows into `LandStartBindings::durability` and `::combat` (the same
`durability_table` and `combat_table` the space start uses, with the land health multiplier), and
`build_land_start` places them in `TacticalContent`. A table without a damageable or armed type binds empty
tables. `LandContentInputs::content_errors` defaults to `skip_object`: a type with a bad combat row is left
out and named in the binding notes. The land step reads the tables: Attack orders, target choice, weapon fire,
projectiles, damage and death run from them (docs/behaviour/land-combat-slice.md), so this is a behaviour
change. The `land-content` identity domain is version 3. The adapter fingerprint `land-content-adapter-v14` includes
formation constants, stopped-pair overlap coefficient, container collision class and jiggle distance, start clip
clock and the scaled building bounds for flight. Land section 18 version 57 retains a flying member's attack leg
and committed altitude alongside its waypoint. The company record `land-companies-v8` adds the effective `OccupationStyle` dimensions for members and
containers to the WLPA-102 hover turn inputs (v7), landing transport and formation data; the adapter includes them too.
Land checkpoint section 18 version 24 interprets the transport group cursor using the next authored
member's `Create_Team` and the company's optional `Max_Squad_Size` at each unload call (LR5-11).
It retains the transport phase, timing, pending objects and cumulative work at the start of each
pending path search's active pass, and restores the `OccupationStyle` dimensions from the bound types for live and
garrisoned units and pending searches without adding checkpoint fields. See `include/eawr/checkpoint/tactical.hpp` for the version history.
A caller that wants the map's statics in the combat tables passes their names in `LoadInput::obstacles`
(`read_land_start_inputs` returns them in `static_tables`).
