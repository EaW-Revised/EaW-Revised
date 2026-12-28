# A unit type is never refused for a value this build does not model

Owner policy (2026-11-26): a lenient content load (`skip_object`, used for every mod and every skirmish start) keeps a
unit type visible whatever it authors. A value outside what the combat or ability tables can carry degrades **its own
part** (a clamp, a default, a dropped weapon or row, dropped geometry) and publishes a warning that names the unit type,
the part and the rule below. A whole type is dropped (a "skipped unit type" note, which also removes its placements) only
for data that cannot be read at all. Strict loads (tests, stock validation) keep refusing, so a regression in stock data
still fails loudly. Stock Forces of Corruption content authors none of these values; its replays do not move.

## Applicability

Project policy for the space combat table (`combat_table`) and ability table (`ability_table`). Where an original rule
exists it is named; most of the clamps below follow one fact from the loader-strictness inventory
([SKI rows](../research/loader-strictness-sk.md)): the debug build reads these tags as unchecked floats (no sign or range
check), so a value the sim's fixed-point arithmetic cannot carry has no original behaviour to copy, and the least visible
degrade is chosen. Rows marked **unverified** need a capture to confirm the original's effect.

## Rules

| Rule | Behaviour | Evidence |
| --- | --- | --- |
| SKP-01 | **A hardpoint or object weapon this build cannot build loses that weapon only.** A scaled bone point that overflows the Q24 range, or any other build error of one weapon, drops that weapon (the hardpoint's target point stays when it was built) and the type keeps every other weapon, hardpoint, ability and collision part. A refused shot is not degraded here: every known one is repaired first (SKP-02, SKP-04, SKP-17), and a new one would still refuse the type. | project policy |
| SKP-02 | **Projectile flight data is repaired, not refused.** A negative flight distance reads as unauthored; a rocket path input outside the geometry domain is clamped into it; a negative lifetime reads as unauthored and one above 2^18 s is clamped; a ROCKET whose curve distance is 0 cannot be subdivided (RFL-09) and flies as an ordinary shot. | debug build: unchecked float reads (SKI-69); the repairs are project policy, **unverified** against a capture |
| SKP-03 | **Recharge and pulse-delay seconds clamp into the supported range.** A negative or unrepresentable product reads as 0, a product above the supported maximum (an hour) reads as that maximum. | debug build: unchecked float reads (SKI-08) |
| SKP-04 | **An engine-disable duration no finite frame count holds never recovers.** It behaves like a negative duration (EN-08): the engines stay disabled with no recovery deadline. | EN-08, SKI-07 |
| SKP-05 | **A manual cooldown outside the player clock reads as the nearest bound.** Negative: no cooldown; above the clock's longest value (1 h): that value. | debug build: unchecked float read (SKI-09) |
| SKP-06 | **A manual turret frame that cannot be made orthonormal drives no manual turret.** The weapon keeps its other data and the hardpoint fires as one with no turret bones. | HPT-09; project policy |
| SKP-07 | **A planetary-weapon timing outside [0, 1 h] clamps.** Negative reads as 0, above an hour as an hour. | debug build: float read (SKI-10) |
| SKP-08 | **An ordinary object turret whose bone axes cannot be normalised drives no turret geometry.** The weapon fires as one whose type authors no turret bones (UA-05). | project policy |
| SKP-09 | **Collision geometry this build cannot place is dropped, the type stays.** A scaled model or collision box, mesh vertex or broad radius that overflows the arithmetic, drops the box, meshes and broad radius with a note; a `Collision_Box_Modifier` above 256 clamps to 256; a target bone that cannot be placed is left out. Oversized props already follow the same rule. | project policy (FD-10) |
| SKP-10 | **Deploy poses this build cannot place are dropped.** Weapons keep their bind points (WDP-01). | project policy |
| SKP-11 | **A survivor bay axis this build cannot turn leaves survivors without a bay direction.** | project policy |
| SKP-12 | **`Stealth_Detection_Time` outside [0, 1 h] clamps.** Unreadable text keeps the default 1.0 s, negative reads as 0, above an hour reads as an hour (WST-09). | debug build: unchecked float read (SKI-24) |
| SKP-13 | **A buzz-droid row this build cannot bind is dropped, the type keeps its other abilities.** No droid object type (WAB-71) or no space speed multiplier constant (MV-01). | project policy |
| SKP-14 | **A spawn offset with nothing to spawn is ignored.** An ability that names no spawnable object ignores its `Target_Position_Z_Offset` (U-10); an inconsistent spawned-object index is treated as an unresolved name (WHE-61: creation skipped, ability retained) and the note names the index. | WHE-61 (debug build) |
| SKP-15 | **An ability profile that fails the sim check loses only the failing part.** The check runs again on each nested handler and each ability row alone; the failing ones are dropped with a note; profile-wide bounds clamp. If nothing usable is left the type keeps no ability profile. | project policy |
| SKP-16 | **A combat profile that fails the combat-table check loses only the part the refusal names.** The refusal's own text picks the weapon, turret, muzzle bones, collision geometry, projectile payload, survivors, planetary or tactical super weapon, target bones, hardpoint target points, or the limit (attack distance, shield radius, weapon count) to neutralise, and the check runs again. The type is dropped only when a refusal names nothing that can be neutralised. | project policy |
| SKP-17 | **An ion stun this build cannot carry keeps the projectile.** A stun duration above the supported hour clamps to it; a stun that lasts no frame (no duration, or a negative one) has no effect and is dropped; the reductions already saturate (IS-10). The projectile, its damage and its weapon stay. | debug build: the stun values are unchecked (IS-10); the clamp is project policy |

## Cases

| Case | Input | Result |
| --- | --- | --- |
| SKP-C1 | A hardpoint weapon authors `Fire_Max_Recharge_Seconds` 100000 and `Fire_Min_Recharge_Seconds` -5. | Strict refuses; a lenient load keeps the type and the weapon with recharge 0 to 1 h and the SKP-03 note. |
| SKP-C2 | A projectile authors a negative `Projectile_Max_Lifetime`. | Strict refuses; a lenient load keeps the weapon, the projectile has no lifetime, SKP-02 note. |
| SKP-C3 | A weapon authors a fire cone of 100000 degrees. | Strict refuses; a lenient load drops that weapon, the type keeps its hardpoints and other weapons, SKP-16 note. |
| SKP-C4 | An ability row fails the sim check. | The row is dropped with an SKP-15 note; the type loads. |

## Unknowns

The original's behaviour for the out-of-range values is unchecked float arithmetic, which this build cannot reproduce
exactly; the clamps are the least visible choice, not a measured match. Unresolved names (`Death_Projectiles`,
`Retreat_Self_Destruct_Explosion`, `Spawned_Object_Type`) follow the earlier rules WSD-01 and WHE-61 and the
"unresolved Death_Projectiles / retreat blast" notes, not this table: the entry is dropped and the type stays.
