# Space projectiles, damage types, shields and regeneration

## Applicability

- Product: Star Wars Empire at War: Forces of Corruption, tactical space, the M2 fixture
  ([m2-skirmish.md](../../plan/phase-2/m2-skirmish.md)). Data comes from the FoC profile of the
  retail corpus: `gameconstants.xml` (the damage constants and the `Damage_To_Armor_Mod` table),
  `projectiles.xml`, `hardpoints.xml` and the unit files (hashes under Sources in the M2 lock).
- Bounded question: what happens to a shot after it is fired ([space weapon fire](space-weapon-fire.md)
  W-06): how the projectile flies, what it hits or misses, how damage types meet armor types, how a
  shield absorbs damage and recharges, how the rest reaches the hull and the hardpoints of
  [space hardpoints](space-hardpoints.md), and what the energy pool pays for. Projectile,
  damage and shield resolution (legacy EAWR-74); the energy pool, the
  recharge phase and the verified defaults are weapon arcs, collision, energy and missiles (legacy EAWR-361).
- Source tags: **research** (the FoC debug build, read under the clean-room rule; evidence IDs
  PD-nn, CF-nn and IR-nn (ion weapons, energy drain and stun) are opaque and their map stays private), **recording** (the fixed-force traces S-15, S-19 and S-28, fog
  revealed, [tests/fidelity](../../tests/fidelity/README.md)), **data** (a tag or value in the FoC
  files), **project** (a remake decision) and **unverified** (not established; the remake picks the
  least visible behaviour).
- Out of scope: visual projectile effects and sounds (live battle presentation), networking, squadron launch (fighter spawning and simulation),
  the AI (tactical AI host). The abilities' multipliers on weapons, shields and energy are in
  [space abilities](space-abilities.md) (space ability implementation).

### Concrete classes and inherited shield data

| Rule | Behaviour | Evidence |
| --- | --- | --- |
| SHC-01 | The ordinary space shield path uses the effective type's shield data and `SHIELDED` behaviour, rather than a whitelist of XML element names. DG-06/13 apply to a deployed `TransportUnit` and to live space bodies authored as `SpaceBuildable`, `SpecialStructure` or `DummyStructure`, including values inherited from a `Template`. Merely resolving an unselected company transport's metadata creates no shield recipient; WHE-49 selects the body that actually enters space. Automatic command sources authored as `SpaceUnit` use the same shield bonus as `UniqueUnit`: WHE-13/18/19/55 govern admission, maximum and current shields. A positive `Passive_Missile_Shield_Radius` declares a passive holder independently of either class spelling (WPJ-17). | Debug build SHC-E01: shield maximum and shield hit consumers; SHC-E02: command target admission and shield contribution; SHC-E03: passive holder predicate and radius getter. Current consumer audit: `load_body`, `load_company`, `durability_table`, `apply_bonuses` and `prepare_projectile_defences`. |

The synthetic shield-class contract loads inherited and overridden points, refresh,
armor and passive radius for these live space bodies. It checks actual absorption,
recovery, command-adjusted shields and passive defence registration, including
equal session hashes on 1, 2, 4 and 8 workers. The same checks cover the additional
registered space-body spellings in the fixture, including `SpaceHero`,
`Space_Indigenous_Unit`, `Space_Unit`, `Freighter`, `SpaceFauna`, `SpaceProp`,
`UnderConstructionShip`, `Mission_Object` and `Props_Wave`. A named
`Leech_Shields_Ability` on a `UniqueUnit` uses the existing WLS-01..05 consumers:
the second fixture checks its authored fields and actual enemy shield drain on all
four worker counts. Its presentation follows the shared beam adapter, including
the lightning consumer described by TBF-06. This audit makes no claim about ground-only
instances, non-live map props or the separate planetary special-weapon path.

## Interface

- Content: the durability table's damage rules (`DurabilityTable::damage`, built by
  `units::durability_table`) and per type its shield, refresh and armor types; the combat table's
  shot profile per weapon (projectile damage, damage type, speed, travel, inaccuracy) and collision
  box per type (`units::combat_table`). A session whose durability table has no damage rules
  behaves exactly as before the projectile, damage and shield resolution work: shots are events only and scripted damage is raw.
- State, hashed only with damage rules: per durable unit its shield, the frame its shield was last
  depleted, the frame of its last projectile hit, its energy and the frames of its next shield and
  energy recharges; the projectiles in flight and the next projectile ID
  ([replay format](../replay-format.md)).
- Outputs: the combat event `projectile_hit` (shooter, weapon, the unit reached, the hardpoint
  damaged, the projectile's position at the start of the frame and the contact point), the
  `hardpoint_destroyed` and `unit_destroyed` events of [space hardpoints](space-hardpoints.md), and
  each shielded instance's shield and maximum in the snapshot.
- Cadence: one projectile step per logical frame (1/30 s); per unit, one shield recharge every
  `ShieldRechargeIntervalInSecs` and one energy recharge every `EnergyRechargeIntervalInSecs`,
  each on the unit's own phase.

## Rules

### What a hit does

| Rule | Behaviour | Source |
|---|---|---|
| DG-01 | A projectile hit runs, in order: the diminishing-firepower factor (DG-05) and the combat modifiers (DG-26), the shield (DG-06 to DG-09), the hull armor (DG-10), then the hardpoint or hull (DG-11). | research PD-01, PD-14, CF-05 |
| DG-02 | Retail also scales damage by base-shield vulnerability, the under-construction multiplier, a retreat, the other combat modifiers (the shooter's damage bonus and the target's defense bonuses from abilities, DG-26 names the one M2 reaches) and, for a shooter owned by an AI player, the AI difficulty's `Damage_Multiplier`. A pending victory gates ordinary damage before scaling (WCC-40, VT-11). Ability damage modes are modelled (AB-29 in [space abilities](space-abilities.md)): the shooter's cause-damage and the target's take-damage multipliers scale a hit. M2 uses none of the rest: the M2 fleet's abilities have no combat modifiers (AB-02, AB-25), no bases or construction, the AI at Normal whose multiplier is 1.0. The construction multiplier is now applied as WCC-41 below; remaining consumers retain their separate boundaries. | research PD-01, PD-17, CF-05; data |
| DG-26 | **A craft out of combat takes more damage** (capital-ship fire against fighters). A projectile hit on a squadron craft is multiplied by 1 minus its type's `Out_Of_Combat_Defense_Adjustment` while the craft is out of combat, and by 1 otherwise. FoC authors -1.0 on every fighter and bomber that sets the tag, so such a hit does twice its damage. The craft's locomotor sets the adjustment each frame it flies: out of combat while its squadron has no target (FM-20, FM-21) and while the squadron flies its approach in formation beyond the strafe reach (FA-07); on a straight dive at the target beyond the reach after the approach (FA-01) and inside that reach (FA-02 to FA-06) it is 0. A hit reads the value its target's locomotor set this frame. FoC's combat modifier is (1 plus the shooter's damage bonuses) times (1 minus the target's defense bonuses); this adjustment is the only term M2 reaches (DG-02). It applies to every projectile hit independently of DG-05's two gates below (confirmed in the decompile: the out-of-combat multiplier sits after the diminishing-firepower block but outside the two checks that gate it). FoC's directed combat clears the adjustment each frame and only the path approach sets it again (research FS-01, FS-02, target collection order and fighter approach), so a squadron is out of combat beyond the strafe reach only while it still follows the path it planned toward the target; the remake models that approach as FA-07, whose path shape is unverified (space-fighters G-F8). Recording: in S-28 every hit on a craft 600 to 710 units from the corvette takes 22.4 (two times 8 x 1.4) or about 14 (two times the DG-05-reduced 7), and every hit within 480 units 11.2 or about 7, on all eighteen craft of runs 2 and 3; the strafe reach is 500 plus the corvette's radius. The remake caps the product at the curve's bound (a Q24 limit no hit reaches). Since station purchasing and reinforcements (legacy EAWR-530) a unit brought in through hyperspace adds its elevated vulnerability to the same defense term for 5 s ([space purchasing](space-purchasing.md) PU-38). FoC applies the modifier with no clamp; the remake bounds the sum at -4 to 1, which no M2 hit passes (-1 out of combat plus -3 arriving). | research CF-04, CF-05; data; recording S-28; debug build (no clamp) |
| DG-05 | A projectile hit is multiplied by the `Diminishing_Firepower` curve only when both gate: the shooter's allow-diminishing-firepower mode flag is on (default on; FoC's data turns it off only for a shooter under a MAXIMUM_FIREPOWER-style ability, herocompanies.xml's Veers AT-AT and a unique unit in uniqueunits.xml, neither in the M2 fleet), and the projectile's internal damage type (`Internal_Damage_Type`, a hard-coded system separate from the XML armor damage types per gameconstants.xml's own comment) is the misc type, the default (verified in the type constructor; only Force Whirlwind and Remote Bomb, land abilities, author another one). When both hold, the curve is evaluated at the seconds since the target's previous diminishing-eligible hit (frames / 30; a unit never hit that way before counts 999,999 frames): the natural cubic spline through the constant's (x, y) pairs, with the end values outside them; FoC's `0, 0.6, 0.3, 0.7, 0.9, 0.9, 1, 1, 2, 1` gives 0.6 for a hit in the same frame, 0.69 eight frames later, 1.0 at one second, up to about 1.18 at one and a half, and 1.0 from two seconds. Two eligible hits in one frame: the second gets 0.6. The remake caps the factor at 256 (the multiplier bound, project; FoC's curve never comes near it). When either gate fails the hit is unscaled and the target's last-hit frame does not move, so a later eligible hit is unaffected by the ones the gates skipped; DG-26 still applies on a gate-skipped hit. Every M2 shooter and projectile has both gates on, so M2 behaviour is unchanged from before the diminishing-firepower gates work. | research PD-07; recording S-15 (every first-burst hit size matches) |
| DG-06 | A unit has a shield only when its type has the `SHIELDED` behaviour; its maximum is `Shield_Points` (not scaled by the space health multiplier). A hit that still has damage meets the shield first: the damage times the `Damage_To_Armor_Mod` of the projectile's damage type against the type's `Shield_Armor_Type`. The shield absorbs as much as it has. A projectile without `Projectile_Does_Shield_Damage` passes the shield untouched. | research PD-02, PD-03; data; recording S-15 (800 shield, first hit exactly 15) |
| DG-07 | What the shield does not absorb is divided by that same multiplier again before it goes on; with a zero multiplier the full damage goes on. | research PD-02 |
| DG-08 | A shield set to zero starts the depletion effect unless it already runs; the effect lasts while fewer than `Depleted_Shield_Disable_Time` seconds (5.0: 150 frames) have passed since. A shield set above zero outside the effect ends it. A shield set to zero also ends an active `DEFEND` ([space abilities](space-abilities.md) AB-17). | research PD-09; recording S-15 (0 at tick 698) |
| DG-09 | During the effect the shield absorbs nothing; each hit with damage adds `Depleted_Shield_Damage_Increment` seconds (0.0 in FoC) to it, up to the current frame. | research PD-03 |
| DG-10 | The rest is multiplied by the `Damage_To_Armor_Mod` of the damage type against the type's `Armor_Type`. A projectile without `Projectile_Does_Hitpoint_Damage` stops here. | research PD-05 |
| DG-11 | The rest damages a hardpoint or the hull. A shot aimed at a hardpoint of the unit it reached goes by its aim (DG-39). Otherwise, with collision meshes (DG-36), the projectile's collided mesh decides: a mesh whose name is some hardpoint's `Collision_Mesh` (ASCII case ignored, the first such hardpoint in `HardPoints` order) sends it to that hardpoint when it is destroyable, and while it has health it alone takes the damage (HD-02, HD-03, HD-21); any other mesh, the shield mesh included, sends it to the hull (HD-20). A hardpoint's mesh stops colliding once the hardpoint is destroyed (DG-38), so a destroyed hardpoint never takes a hit. Without meshes (a table that has only the box) the hardpoint the shot aimed at takes it when the projectile reached the unit it was fired at, as before the retail time-to-kill comparison work. | research PD-06 (the collided mesh names the hardpoint; the debug build looks it up by `Collision_Mesh`), recording S-45 and S-49 (retail time-to-kill comparison hit log: hits on `HP_*_Coll` meshes, none after that hardpoint's death) |
| DG-39 | **The aim decides, not the mesh** (hardpoint-directed damage routing). A projectile that reaches the unit it was fired at, from a shot aimed at one of that unit's hardpoints (every shot at a unit with a live targetable hardpoint, space-weapon-fire W-10), is routed by that hardpoint's `Collision_Mesh`, whichever mesh it met (the hull, `COLLISION`, `shield` or another hardpoint's): the first hardpoint in `HardPoints` order whose `Collision_Mesh` equals it (ASCII case ignored) takes the damage when it is destroyable and has health. If that hardpoint is already destroyed the rest is lost: neither it nor the hull takes anything. A non-destroyable one, or an aimed hardpoint without `Collision_Mesh`, sends it to the hull. The shield still absorbs first (DG-06). The mesh met still decides whether and where the shot hits (DG-36 to DG-38). So a capital ship's hull loses health only through the hardpoint coupling (space-hardpoints HS-02) while shots aim at its hardpoints; it dies with its last destroyable hardpoint (HD-21), not through its hull. Shots aimed at no hardpoint (a unit without live targetable ones), and hits on a unit other than the one fired at, keep DG-11. | research PD-34 (the damage entry replaces the collided mesh name with the aimed hardpoint's `Collision_Mesh` when the projectile's original target is the damaged unit and it names a hardpoint; the projectile hit path does not opt out), PD-06; recording S-45 and S-49 (retail time-to-kill comparison, both seeds): every sampled drop of the Nebulon-B's hull sits on the HS-02 cap min(1, S/T + 0.2); direct hull loss 0 over 1522 to 2326 ticks, with the shield down from tick 1032 and hundreds of laser hits on its hull meshes |
| DG-12 | The damage type of a hardpoint's shot is the hardpoint's `Damage_Type`, else the projectile's, else `Damage_Default`. A pair that the table does not author multiplies by 1: FoC fills the whole damage-by-armor table with 1 before it reads the `Damage_To_Armor_Mod` rows, and reads a negative entry as 1 as well. A pair authored twice keeps the later row. | research PD-10, PD-16, PD-27; data |

WCC-41: space damage reads `Under_Construction_Damage_Multiplier` (stock 2.0).
The recipient must have `TACTICAL_UNDER_CONSTRUCTION`; XML class and low current
hull alone do not qualify. The multiplier follows diminishing firepower and precedes
retreat, shield and armor handling, including scripted and environmental damage.
Immutable sorted type membership in the damage rules gives every delivery the same
classification without storing new state. Completion replaces the type, so the
completed structure receives ordinary damage. Content selections without construction
types do not bind the scalar, preserving identities for unaffected scenes.
Missing or malformed authoring reports
a load note and uses neutral scaling: a recoverable project fallback, not a claimed
debug-build default. Existing fixed-point arithmetic limits bound the multiplier to
[0, 256], with a load note for clamping. Land binding remains outside this change.
Evidence: debug-build damage-entry read, construction predicate and scale order,
cross-checked against WC-04 / PD-07.

### Shields over time

| Rule | Behaviour | Source |
|---|---|---|
| DG-13 | Every `ShieldRechargeIntervalInSecs` × 30 + 0.5 frames, truncated (3.0 s: 90 frames), a shield gains `Shield_Refresh_Rate`, up to its maximum. Each unit keeps its own phase: its first recharge comes a synchronized draw of 0 to interval − 1 frames after it enters, then one every interval. | research PD-08, PD-26; recording S-15 (the Tartan gains 10 at ticks 92, 182, 272 and so on, the Nebulon-B at 97, 187 and so on) |
| DG-14 | On a type with shield-generator hardpoints the gain is scaled by the share of them not destroyed. | research PD-08 |
| DG-15 | During the depletion effect a recharge stops at `Depleted_Shield_Regen_Cap` (0.25); after it the recharge clears the effect. | research PD-08, PD-09; recording S-15 (0.25 at tick 722, kept while hit) |
| DG-16 | A unit with an energy pool pays for each recharge from it, and gains nothing when the pool is short (EN-04). | research PD-04, PD-08, PD-23 |
| DG-17 | When the last shield generator of a type that has them is destroyed, the shield drops to zero and never recharges again (HD-12). | research PD-19 |

### Energy pool

| Rule | Behaviour | Source |
|---|---|---|
| EN-01 | A type with the `POWERED` behaviour has an energy pool whose maximum is `Energy_Capacity`. A unit enters with a full pool. A type without `POWERED` has no pool. In M2 every ship, craft and station is `POWERED`: the Tartan 4,500, the Nebulon-B and the Acclamator 3,000, the Corellian corvette 1,500, the fighters and bombers 500 and the stations 5,000. | research PD-22; data |
| EN-02 | Every `EnergyRechargeIntervalInSecs` × 30 + 0.5 frames, truncated (5.0 s: 150 frames), the pool gains `Energy_Refresh_Rate`, up to its maximum, on the unit's own phase as in DG-13. A type that needs base power loses all its energy while its base is unpowered; no M2 type does. | research PD-22, PD-26; data |
| EN-03 | *Project:* in one frame the object weapon draws first (targeting), then the pool recharges, then the shield. FoC services a unit's behaviours in the order it keeps them in; that order is not traced. | project |
| EN-04 | A shield recharge (DG-13 to DG-15) that raises the shield costs the rise times `EnergyToShieldExchangeRate` (5.0). The cost follows the rise as the maximum and the depletion cap leave it, so a nearly full shield costs little. A pool holding at least the cost pays it and the shield rises; a pool holding less pays nothing and the shield keeps its value until the next recharge. A type without a pool recharges free. | research PD-23 |
| EN-05 | The unit's own weapon (`Projectile_Types`) draws `Projectile_Energy_Per_Shot` from the pool for each shot. When its countdown allows a shot, a pool holding less than the cost fires nothing: the countdown stays at zero and the burst keeps its shot (the first shot of a burst; a later pulse is spent first, W-06a), so it fires on the first frame the pool holds enough. The cost is paid after the shot is fired. A unit without a pool never fires a weapon that costs energy. | research PD-24 |
| EN-06 | Hardpoint weapons never draw energy, whatever their projectile's `Projectile_Energy_Per_Shot`: the FoC capital lasers author 10 to 20 a shot, and it never applies to them. The energy check and drain sit only in the unit's own weapon service. That service fires the unit type's `Projectile_Types` entry from the unit's firing bones; the hardpoint index it carries (or its "none" value) is the target's aimed hardpoint, used to pick an ability's projectile override, not the shooter's weapon. A hardpoint fires through its own routine, which creates its projectile directly and looks up no energy behaviour. Nothing else calls the check or the drain. (Re-verified for the energy pools and recharge phases review.) | research PD-24, PD-25 |
| EN-07 | **Ion drain** (ion weapons, energy drain and stun). A projectile with `Projectile_Does_Energy_Damage` drains the pool of the unit it hits. The drain comes after the shield (DG-06) and before the division of DG-07: what the shield left, still multiplied by the damage type's `Damage_To_Armor_Mod` against the unit's `Shield_Armor_Type`, is taken from the pool up to what the pool holds, and only the rest is divided back and goes on. A unit with a pool is drained even without a shield, at the multiplier of its shield armor type; a unit without a pool loses nothing. During the shield's depletion effect (DG-09) the whole scaled hit drains the pool. Only a projectile drains: scripted damage (DG-20) never does. A drained pool then pays for no shield recharge (EN-04), so an ion weapon keeps a shield down. | research IR-01, IR-02; data |
| EN-08 | A projectile with `Projectile_Disables_Engines_When_Power_Drained` that drains anything also takes the unit's engines offline for its `Projectile_Disable_Engines_Duration`. The enable flag defaults to off; an absent duration defaults to zero seconds. Any negative duration disables without a recovery deadline, and later finite disables cannot shorten it. Nonnegative durations truncate to logical frames and repeated hits keep the later deadline; there is no one-hour authoring limit. The implementation reserves its largest frame-duration value for no expiry and refuses finite durations that cannot fit the remaining frame storage. The starting M2 fleet never fires such a projectile, but the production roster includes the B-wing and TIE Defender: their `Proj_Ship_Ion_Cannon_Small` sets it and authors 20 seconds. A shield that absorbs the entire hit, an empty pool or a unit without a pool gives no positive drain and starts no disable. The energy drain itself follows EN-07. | debug build; research IR-01, IR-03; data |
| EN-09 | **Temporary engine deadline.** On a unit with a locomotor, a nonnegative duration becomes trunc(seconds x 30) frames. The new deadline is the later of the old deadline and the hit frame plus the duration: repeated hits extend to the later end, rather than adding durations. Engines recover when the service frame reaches the deadline. Permanently destroyed engine hardpoints never recover through this timer. While engines are offline the maximum speed uses `Engines_Disabled_Speed_Modifier` (HD-11); engine-gated abilities are unavailable and active `TURBO`/`SPOILER_LOCK` ends as for engine loss (AB-16). Disabling engines resets the movement formation; recovery resubmits its movement, unlike ion stun's unchanged move under way (IS-05). The remake replans a capital move through its existing command/tracking phase and reads the factor every frame for squadron craft. Negative durations have no recovery deadline (EN-08). Exact retail/remake movement-replan latency is unverified. | debug build IR-15 to IR-20 (2026-10-03: engine disable, deadline service before behaviours, movement reset and maximum-speed modifier); data |

In M2 only the object weapons of the X-wing, TIE Fighter and TIE Interceptor cost energy (5 a
shot); at their burst rates they spend well under the 300 a pool regains every 150 frames. The
shields decide who can run dry. A recharge costs 50 on the Tartan, 75 on the corvette and 250
on the Nebulon-B, all within what their pools regain. The Acclamator's costs 310 every 90 frames
against 400 every 150. After about two minutes of recharging without a break its pool runs dry,
and it then gains about 80 shield every 150 frames instead of about 103.

### Ion weapons

The M2 ion weapons include energy drain and stun. Ordinary ion weapons counter shields by
damaging them and draining the pool; the targeted ion shot damages shields and stuns without
draining energy. Neither projectile family damages hulls or hardpoints (DG-10).

#### Inventory of the starting fleet and production roster

This inventory follows the effective FoC XML from the pinned starting types through
`Tactical_Buildable_Objects_Multiplayer`, `Next_Level_Base`, squadron members and spawned
squadrons. It includes the production roster loaded by `units::load_unit_tables`, not only
the tick-zero fleet (SK-20 to SK-24). Station upgrades make the level-3/4/5 entries relevant
to M2 ([space purchasing](space-purchasing.md) WPR-50, WPR-52).

| Carrier | Ion hardpoints or ability | Projectile and damage before modifiers |
|---|---|---|
| `Calamari_Cruiser` (MC80, starting fleet) | `HP_Calamari_Cruiser_Weapon_FL`, `HP_Calamari_Cruiser_Weapon_FR` | `Proj_Ship_Ion_Cannon_Large`, 40 each: the hardpoint's own positive damage overrides the projectile's 20 (DG-25) |
| `Y-Wing_Squadron`, its `Y_Wing_Squadron_Container` and `Y-Wing` craft (starting fleet, station spawn and production) | `ION_CANNON_SHOT`, one override bolt per craft; container recharge 20 s | `Proj_Ion_Cannon_Medium_Laser_Blue`, 50; AB-60 to AB-69 |
| `Skirmish_Rebel_Star_Base_3` | `HP_Rebel_Station_Three_IC` | `Proj_Ship_Ion_Cannon_Large`, 20 |
| `Skirmish_Rebel_Star_Base_4` | level-3 ion hardpoint plus `HP_Rebel_Station_Four_IC` | same, 20 each |
| `Skirmish_Rebel_Star_Base_5` | level-4 ion hardpoints plus `HP_Rebel_Station_Five_IC` | same, 20 each |
| `Skirmish_Empire_Star_Base_3` | `HP_Empire_Station_Three_01` | `Proj_Ship_Ion_Cannon_Large`, 20 |
| `Skirmish_Empire_Star_Base_4` | level-3 ion hardpoint plus `HP_Empire_Station_Four_00` | same, 20 each |
| `Skirmish_Empire_Star_Base_5` | level-4 ion hardpoints plus `HP_Empire_Station_Five_01` | same, 20 each |
| `Star_Destroyer`, `Accuser_Star_Destroyer` | `HP_Star_Destroyer_Weapon_ML`, `HP_Star_Destroyer_Weapon_MR` | `Proj_Ship_Ion_Cannon_Large`, 20 each |
| `Admonitor_Star_Destroyer` | `HP_Thrawn_SD_Weapon_ML`, `HP_Thrawn_SD_Weapon_MR` | `Proj_Ship_Ion_Cannon_Large`, 20 each |
| `Home_One` | `HP_HomeOne_IC_BL`, `HP_HomeOne_IC_BR`, `HP_HomeOne_IC_FL`, `HP_HomeOne_IC_FR` | `Proj_Ship_Ion_Cannon`, 10 each |
| `B-Wing` (through `B-Wing_Squadron`) | two authored entries of `HP_BWING_ION_00`; XML classifies these as laser hardpoints | `Proj_Ship_Ion_Cannon_Small`, 20 each |
| `TIE_Defender` (through `TIE_Defender_Squadron`) | `HP_TIE_DEFENDER_ION_00`, `HP_TIE_DEFENDER_ION_01`; XML classifies these as torpedo hardpoints | `Proj_Ship_Ion_Cannon_Small`, 20 each |
| `TIE_Defender_Squadron`, its `TIE_Defender_Squadron_Container` and `TIE_Defender` craft | `ION_CANNON_SHOT`, container recharge 25 s | `Proj_Ion_Cannon_Medium_Laser_Blue`, 50 before the firing hardpoint's override (AB-66, DG-25) |

Data evidence: `starbases.xml`, `spaceunitscapital.xml`, `spaceunitsfighters.xml`,
`squadrons.xml`, `uniqueunits.xml`, `units_hero_empire_thrawn.xml`,
`units_space_rebel_bwing.xml`, `units_space_empire_tie_defender.xml`, `hardpoints.xml`,
`hardpoints_underworld.xml`, `projectiles.xml` and `gameconstants.xml`, including inherited
`Variant_Of_Type` fields. Searching only for `HARD_POINT_WEAPON_ION_CANNON` misses the
B-wing and TIE Defender's ordinary ion weapons.

The large ordinary ion projectile uses `Damage_IonCannon_LRG`: x3 against `Shield_Capital`
and `Shield_Frigate`, x2 against `Shield_Corvette` and `Shield_Fighter`. The other two
ordinary ion projectiles use `Damage_IonCannon`: x1 against these shield types. All three
damage shields, drain energy and do no hitpoint damage; none applies ion stun. Only the
small one requests temporary engine disable (EN-08, EN-09). The targeted override instead authors
`Damage_Fighter`, shield damage and a stacking ion stun, with no energy or hitpoint damage;
the firing hardpoint's damage type still wins (DG-12, AB-66).

The level-3/4/5 station hardpoints use the same shot-profile and hit path as the MC80:
`units::combat_table` includes ion-cannon hardpoints and carries the projectile's flags;
the projectile hit applies EN-07 to the target's pool after shields. Their ordinary shots
drain without stunning; a station receiving a targeted ion shot can be stunned when it has
`ION_STUN_EFFECT` (IS-02). No level-1/2 Rebel or Empire station carries an ion weapon.
A laser or turbolaser hit
damages the shield and then the hull (DG-06 to DG-11) and never drains; an ion hit damages the
shield and drains, and its hull share is cut to nothing at DG-10 because it has no
`Projectile_Does_Hitpoint_Damage`.

| Rule | Behaviour | Source |
|---|---|---|
| IS-01 | A projectile with `Projectile_Ion_Stun_On_Detonation` stuns the unit it hits, after its damage (DG-01) and whether or not the hit did damage. It carries its stun: `Projectile_Ion_Stun_Duration` seconds as trunc(seconds x 30) frames (at least one), `Projectile_Ion_Stun_Speed_Reduction_Percent` and `Projectile_Ion_Stun_Shot_Rate_Reduction_Percent` (fractions: FoC's 0.5 halves), and `Projectile_Ion_Stun_Stack_Duration`. FoC's Y-wing shot: 1.0 s (30 frames), 0.5 and 0.5, stacking. A hit that destroys the unit stuns nothing. | research IR-04, IR-05; data |
| IS-02 | Only a unit whose type has the `ION_STUN_EFFECT` behaviour is stunned. In M2 that is every capital ship, frigate, corvette and station; fighters and bombers are never stunned. FoC also skips a unit that is in hyperspace; no unit in an M2 battle is, so the remake stuns every unit with the behaviour. | research IR-04, IR-05, IR-14; data |
| IS-03 | A unit is stunned from the hit's frame until its end frame; at the end frame the stun ends (its effect hides and its cuts stop). | research IR-04, IR-06 |
| IS-04 | A stacking shot on a unit whose stun ends at or after the hit's frame adds its frames to that end; any other hit ends the stun its frames after the hit's frame, replacing a longer one. Three Y-wing hits in one second keep a unit stunned for three. | research IR-04 |
| IS-05 | While stunned, the unit's maximum speed is multiplied by 1 minus the speed reduction, after the ability speed multiplier and the lost-engines factor (HD-11, AB-24). FoC changes only the maximum; acceleration and deceleration keep their values (FoC's own reading of them was not traced: **unverified**). The cut reaches a move when it is planned: a move under way keeps its speed when a stun starts or ends, and a move ordered while a unit is stunned keeps the cut speed for its whole length. In a retail recording, a Tartan cruising under a move order kept its speed exactly through about three seconds of stacked stuns (G-D9). FoC reads the cut maximum through the type's speed (IR-07), and the locomotor follows a path it has already made (IR-14). Whether a move planned during a stun speeds up when the stun ends is not traced (**unverified**). The latest shot's reductions apply: FoC keeps one cut per projectile type and, across types, the smallest cut; M2 has one stun type. | research IR-04, IR-07, IR-08 |
| IS-06 | While stunned, each hardpoint weapon fires at a rate r = 1 minus the shot rate reduction. After a burst its recharge (W-rules with AB-21's weapon delay) is divided by r when r is in (0, 1), rounded half up, and its next burst has trunc(pulse count x r + 0.5) shots (at least one fires: an empty count recharges after each shot); between two shots of a burst the gap (with AB-21's weapon delay) is divided by r, rounded half up, and a rate of zero ends the burst. A countdown already running keeps its length. FoC's 0.5 doubles the capital lasers' recharge and gaps and cuts a burst of five to three. The unit's own object weapon is not slowed (**unverified**; no stunnable M2 type has one). | research IR-09, IR-08 |
| IS-07 | A stun ends an active `DEFEND` (early, AB-12), and `DEFEND` may not switch on while the unit is stunned ([space abilities](space-abilities.md) AB-14). | research IR-04; AB-R02 |
| IS-08 | A projectile with a `Projectile_Ion_Stun_Radius` above zero stuns every enemy unit within the radius of its contact point instead of the unit it hit (that unit is stunned only as one of them): each stunned unit has the `ION_STUN_EFFECT` behaviour (IS-02), is alive, and belongs to a player hostile to the shooter's; friends and units outside the radius are untouched, and each stun runs the rules above (IS-01 to IS-07, IS-10). Units are visited in ascending entity order. No stock projectile authors a radius; Halo: Humanity's Retaliation's Shiva and Bident missiles do (the loader no longer refuses them). Only a hit delivers it: a shot that ends without a hit (range, lifetime) stuns nobody (**unverified** against the original). The Y-wing shot's other stun tags (`Projectile_Stun_On_Detonation` and its radius of 300) reach only units with the `STUNNABLE` behaviour, which no M2 space type has, and clear stealth, which no M2 unit uses: not modelled. | research IR-05, IR-10; data |
| IS-10 | FoC range-checks neither `Projectile_Ion_Stun_Speed_Reduction_Percent` nor `Projectile_Ion_Stun_Shot_Rate_Reduction_Percent`. It stores the authored float, and a stunned unit gets a modifier of minus that value on its speed and fire-rate lists. Those lists floor their total at -0.99 and have no upper cap, and a consumer reads the factor as 1 plus the total (the hardpoint's fire rate is that factor times the unit-mode multiplier). So a reduction of 0.99 or more (a mod's `100.00` or `0.999f`) gives a factor of 0.01, never zero or below; a negative reduction gives a factor above 1 (faster, a larger burst); 0 adds no modifier. The remake floors the factor at 0.01 (`ion_reduction_factor`) and caps nothing above; the loader only saturates a magnitude above 1024 (Q24 safety, not a FoC limit). This differs from the earlier reading only at exactly 1.0 (factor 0, a halted burst): no FoC projectile authors 1.0 or more or a negative value. The `f` suffix of `0.999f` is the XML float reader's concern (mod compatibility) (legacy EAWR-1286), not this rule. | research IR-04; the debug build (the stun's apply step, the combat modifier lists, the hardpoint fire step) (legacy EAWR-4589) |
| IS-09 | A stunned unit shows its model's ion-stun emitters (proxy prefix `pi`, in the model and its attached sub-models) from the hit until the stun ends (IS-03); every hit of a stacking stun shows them again. FoC keeps a proxy's authored hidden flag in the same code flag the emitter-type switch clears, so an authored-hidden `pi` proxy shows too: the Tartan's `pi_damage_elec_cap00` (`pi_damage_elec_cap00.alo`, a blue electric particle system on its bone) runs for the stun's whole length. When the stun ends the proxy is hidden again: it stops emitting and its particles drain, as a hidden proxy's do (battle presentation BP-65). A unit that dies loses its model and its emitters with it (the death clone runs only its authored-visible proxies, BP-46). The retail recording (ion weapons, energy drain and stun, G-D9) shows the stunned Tartan covered in this blue electric effect for about three seconds, three stacked one-second stuns. The snapshot carries each stunned instance's frames left; the viewer reads them. Initializing `ION_STUN_EFFECT` hides the model's ion-stun emitter type before any hit, including authored-visible `pi` proxies; the initialization uses the same hide operation as stun expiry. A type without that behaviour keeps its authored proxy visibility. This corrects the earlier assumption that an authored-visible ion proxy would run until its first stun ended: the debug build's behaviour initialization explicitly clears the effect. The viewer uses the loaded durability profile's behaviour flag for this gate, including attached sub-models. | debug build (model load, emitter-type switch, IR-04, IR-06); retail recording G-D9 |
| IS-11 | **A stunned unit's shield does not recharge.** Its recharge turns keep their schedule and add nothing while the stun runs; the first turn after the end frame recharges as usual. Hits without a stun do not delay or pause the recharge. | debug build (WHZ-30, FC-13); capture 2026-12-21, Remake 4.0 Overseer on the debug build: no recharge for the length of a 14 s ion-torpedo stun, first tick on schedule after it, while laser and torpedo fire without stun left the 2 s ticks running |

The Victory's `pi_damage_elec_SD00` is a continuous random-surface mesh emitter:
3,500 particles per second, a saved age of 0.5 seconds, opaque cyan color keys,
additive blend, and `p_particle_master.tga`. FoC's particle allocator derives the
independent emitter pool from the ceiling of rate times maximum age and caps it
at 5,003 particles before parent/vertex multiplication (the debug build). The
remake's admitted ion-stun mesh
proxies use the authored rate and saved maximum age, with one 30 Hz scheduling
step of slack and the same 5,003 ceiling. Their former generic 256-particle pool
dropped most electrical births (legacy EAWR-1187); color, size, texture, emission schedule
and hull binding are unchanged. Burst, parent and every-vertex systems retain
explicit allocation policy. The lit Victory GPU contract checks a population of
at least 1,700 particles, no capacity drops, and completed drain; the retail
Victory clip and initial/current captures (legacy EAWR-900) are in
`out/eyecheck/playtest-1187/`.

### Scripted damage

Scenario staging uses Lua `Make_Invulnerable(true)` in the recorder. The scenario runner
applies the following protection to its private durability table; ordinary skirmish and
replay loading leave it off. As with `hold_fire`, all staged occurrences of a type must
agree, including squadron craft, or the runner rejects the scenario.

| Rule | Behaviour | Source |
|---|---|---|
| DG-40 | Script invulnerability blocks ordinary damage before shield absorption, energy drain, hull loss or hardpoint loss. Hardpoints retain their destroyability, health, collision meshes and targeting eligibility. Privileged Lua `Take_Damage` bypasses protection, as does the vehicle-thief category (outside this scenario runner). On a squadron, Lua applies protection to each member. In a live tactical session the same effect comes from the per-unit flag that Lua `Make_Invulnerable` sets (TL-03 in foc-tactical-ai.md): the flag is checked next to the type flag, and a flagged unit also raises no retaliation. An ability's own damage (the super laser and energy beams, miscellaneous ability damage) is ordinary damage and is blocked too: in a retail recording (FoC, 2026-12-17) (legacy EAWR-10802) an invulnerable cruiser stood unharmed through a Death Star II super laser burn. | debug build; recorder staging; WR-33; S-40 |
| DG-41 | **A hardpoint's attached model is part of its owner's model box.** The type's load adds each hardpoint's `Model_To_Attach` to the owner's model as one sub-object at its `Attachment_Bone`, and the model's bounds are recomputed. The attached model is collision-enabled as a whole, so the box of all its meshes, collidable or not, joins the owner's collision box (before `Scale_Factor`). What reads that box (the projectile query, blast, targeting, the open-position search SSU-13, placement and its footprint's hard extents AV-05, AI proximity, weaken, formation spacing) sees it, and DG-36 to DG-39 then run on the meshes. A skeleton-only owner (bones, no mesh, for example a mod's orbital satellite grid whose satellites are all `Model_To_Attach` hardpoints) collides through the same union. A model with no collidable mesh and no attached model keeps no box here (the original gives it -1 to 1). | debug build (type load, model sub-object add and bounds recomputation; WPJ-22, WPJ-24); retail bench 12-11 (the Interceptor IV's ring step, SSU-13); Remake 4.0 and Clone Wars Holdouts `Satellite_Defence_Grid` (legacy EAWR-10068, EAWR-10434) |

| Rule | Behaviour | Source |
|---|---|---|
| DG-20 | With damage rules, scripted damage (HD-30, the Lua `Take_Damage`) meets the shield first like a hit (DG-06 to DG-09) but with no projectile: the shield stage multiplies by the default damage type's (`Damage_Default`) `Damage_To_Armor_Mod` against the unit's `Shield_Armor_Type` (WCC-46) and the remainder is divided back by it (DG-07, WCC-49); the hull stage has no armor multiplier and there is no diminishing firepower. What the shield leaves goes to the named hardpoint or the hull (HD-02, HD-20). | research PD-15; recording S-15 (400 on a laser hardpoint at tick 500 takes 400 shield and leaves the hardpoint), S-18 |

### Projectiles

| Rule | Behaviour | Source |
|---|---|---|
| DG-21 | A shot (W-06) of a weapon with a projectile becomes a projectile at the shot's origin. It moves from the next frame on. | research PD-12 |
| DG-22 | It flies in a straight line toward the shot's aim point at the projectile's `Max_Speed` per frame (25 for the M2 capital lasers). A `MISSILE`-category projectile homes instead (MS-01 to MS-07). Rockets, bombs and grenades have paths of their own in FoC; no M2 weapon fires one. | research PD-12, PD-30; recording S-15 (a shot at tick 4 hits at 35, about 790 units away) |
| DG-23 | Its travel ends at the hardpoint's fire range, `Fire_Range_Distance` x (1 + the unit's fire-range bonus, WFR-01) (an object weapon: the type's `Targeting_Max_Attack_Distance`, WWP-48; the projectile's `Projectile_Max_Flight_Distance` only stands in for a type that authors none) plus the target's soft radius, its squadron container's radius for a craft target unless the shooter is melee, and the height between its origin and aim point (WWP-27). The combat table shares the scaled type geometry (AV-05, WWP-21), including craft without a movement layer. A formed container uses the length of its ideal box's two hard extents; an unformed container uses its type radius. Synthetic profiles fall back to movement footprints or collision half extents. | debug build; research PD-10, PD-18 |
| DG-24 | A hardpoint's shot is aimed off its led point (space-weapon-fire W-10, W-11) by a draw in [-r, r] on each axis, r = the planar distance from the weapon midpoint to the aim point before the lead × the inaccuracy / the hardpoint's fire range (`Fire_Range_Distance` x (1 + the unit's fire-range bonus), WFR-01; debug build: the scatter reads the fire-range getter). The inaccuracy is the `Fire_Inaccuracy_Distance` of the first row that names one of the target's categories, **doubled**: the debug build returns the authored distance plus the distance times a mode factor that is 1 outside land battles (on land it is one minus the weather's accuracy modifier), so in space every shot scatters twice as far as the XML says (retail time-to-kill comparison). On land the factor is two minus the weather's accuracy modifier (WLEN-19), 1 without weather, so a land shot scatters as far as the XML says. A type's `Targeting_Fire_Inaccuracy_Fixed_Radius` above zero replaces the whole rule, for its object weapon and its hardpoints alike: a uniform draw on each of the three axes within **twice** the authored radius (the same mode factor; the Broadside's 120 scatters up to 240, so its missiles rarely meet the turret they aim at and their blast reaches fewer hardpoints). An active ability's `Targeting_Fire_Inaccuracy_Fixed_Radius_Override` and a corruption radius are used as given, not doubled. No M2 type authors the tag (Broadside and Marauder cruisers and an underworld defense satellite do). **The object weapon's scatter** (retail dogfight outcome comparison) is the same draw, with r = the spatial distance from the firing bone to the led point × the type's `Targeting_Fire_Inaccuracy` row for the target, doubled in space as above / its `Targeting_Max_Attack_Distance` (as authored, without modifiers); its cone (space-weapon-fire W-09) is then tested on the scattered point. No space unit in FoC's data authors `Targeting_Fire_Inaccuracy` (ground units do), so no M2 object weapon scatters. The `Fire_Inaccuracy_Distance` rows every FoC fighter authors are not read for its object weapon: the debug build parses that tag only into hardpoint data. The S-97 and S-98 shot logs agree: retail's fighters land 87 to 93 % of their shots on other fighters. | research PD-11, CF-03 (retail time-to-kill comparison: the doubling); debug build (retail dogfight outcome comparison: the object weapon's scatter, its getter, and the tag table rows of both tags); data; recording S-97, S-98 (retail dogfight outcome comparison shot log) |
| DG-25 | Damage: the hardpoint's own `Projectile_Damage` when it authors a positive one, else the projectile's `Projectile_Damage` (ion weapons, energy drain and stun). Of the space hardpoints only the MC80's (`HP_Calamari_Cruiser_Weapon_*`: 40 on its two forward ion cannons, whose projectile authors 20, and 20 on the other four), the Victory's and the Assault Frigate's author one. | research PD-10, IR-12; data |
| DG-30 | Each frame, after targeting and before the frame's commands, every projectile in flight at the start of the frame flies one step. Hostile players are tried in ascending player ID, then each player's separate persistent projectile-collidable tree supplies candidates in its ray collection order. The first eligible object with mesh contact (DG-36), craft-sphere contact (DG-37), or a synthetic fixture's box contact wins; distance and entity ID do not reduce contacts across objects. The shooter is excluded. On a hit the projectile is spent. | debug build; research PD-12, PD-13; WWP-66, WHZ-51 |
| DG-30a | The ray walk rejects a node whose bounds miss the closed segment, tests its stored links in slot order against their world bounds, then visits child zero and child one. Collected links are prepended, so the candidate list reverses the matching walk. Queries preserve tree history. | debug build |
| DG-30b | Object registration admits according to the type's living or dead projectile-collision permission. Killing sets the dead flag and zero health, then requests destruction; the manager queues deletion before its later removal detaches the owner and global collision links. Ownership change removes the old owner link and inserts a new owner link. Setting a container parent or the limbo bit alone does not change membership; those setters perform no tree operation. The remake's live-object tree admits collision-bearing profiles with `Collidable_By_Projectile_Living`; death decorations remain outside the live simulation. | debug build; WWP-66 |
| DG-30c | A changed position marks the transform dirty unless an immediate update is requested. Object service refreshes a dirty transform after its serviced behaviours; transform refresh sends the object's current world bounds to every attached culling link. A changed box that no longer fits strictly inside its node climbs to the first containing ancestor, or the root, and appends there. Removal fills the leaving slot with the last link. | debug build; CO-05, CO-06 |
| DG-30d | Insertion seeks a containing node; a node with more than 16 links requests a rebuild. More than one fifth of the object's count migrating between nodes also requests one. Service rebuilds only after more than one second since the last service. Rebuild splits small objects on the longest axis, child zero taking the lower half; it stops below four links or at depth 17. At 16 or more links it uses 16 centre buckets; smaller sets sort by centre. A half extent above 500 stays at the root after the small links. Node bounds grow by 10 percent after rebuild. | debug build; CO-04, CO-07 to CO-09 |
| DG-30e | The player list is constructed by repeatedly appending the lowest player ID not yet included, then assigning that order's player indices. Projectile queries walk this list and apply the ordinary hostile relationship gate before querying a player's tree. | debug build; WHZ-51 |
| DG-30f | *Project:* workers prepare world boxes alongside targeting boxes, then the existing ordered box commit updates separate projectile trees in ascending entity ID. Queries read immutable staged trees during the projectile phase. The canonical `COLL` state contains owner trees, ordered links, bounds, migration counters and service state, including retained empty-tree history after first admission. Synthetic fixtures share the same contact ordering. The Q24 split sort preserves prior order for equal centres; the debug build's small-set comparator does not specify an equal-centre tie. | project; ADR-009, DG-30a to DG-30e |
| DG-30g | Detaching a projectile's linked target clears its original-target and missile-target links and their hardpoint indices; it does not destroy the projectile. Direct flight continues with ordinary collision and movement. A hit on another craft after the selected target dies is therefore permitted independently of the first-contact order. The remake's contact diagnostic retains the historical target selected at fire, so post-death hits remain visible rather than disappearing from the count. | debug build; MS-05; project diagnostic |
| DG-31 | A type's collision box is the model-space box around its model's collidable meshes, each placed by its bone's bind frame, scaled by `Scale_Factor` and turned by FoC's +90 degree model turn ([R-ROT-01](p1-effective-environment.md)). A type without collidable meshes cannot be hit. Since retail time-to-kill comparison the box and the box around every mesh only gate the mesh test of DG-36; a table without meshes (the synthetic contract fixtures) is hit by the box itself. | project |
| DG-32 | Any eligible unit of a hostile player in the path can be hit, not only the target; neutral players, allies and the owner's own units are passed. The same WHZ-51 relationship gates ordinary targeting and commands. | research PD-13; WWP-66, WHZ-51; targeted debug-build recheck |
| DG-33 | A projectile that hits nothing adds its speed to its travel and ends when the travel reaches its maximum: an out-of-range miss. The whole step is tested for a hit before the travel is counted, so the step that ends the flight can still hit up to one step (`Max_Speed`) past the maximum; the step is not clipped. The flight ends by distance, not by `Projectile_Max_Lifetime` (retail uses the lifetime only for a zero maximum travel or a grenade). | research PD-12, PD-21 |
| DG-34 | Hits apply in ascending projectile ID. A unit killed by an earlier hit leaves at once; a later projectile that reached it is spent without effect. | project |
| DG-35 | `Allow_Opportunity_Fire_When_Idle` and `Allow_Opportunity_Fire_When_Targeting` default to yes (W-04): FoC's hardpoint data sets both unless the hardpoint says otherwise. | research PD-20; recording S-15 (the untagged Nebulon-B laser fires at the Tartan) |
| DG-36 | **Meshes, not a box** (retail time-to-kill comparison). A projectile's step hits a unit when it meets a triangle of one of the unit's collision meshes: every mesh of its model with collision enabled, hidden or not (`COLLISION`, the hull and `Lighting` meshes, the `HP_*_blast` meshes and `shield` on the Nebulon-B), then every collision-enabled mesh of each hardpoint's `Model_To_Attach`, placed at the hardpoint's `Attachment_Bone` (where the `HP_*_Coll` meshes that `Collision_Mesh` names live). Each vertex is placed by its bone's bind frame, scaled and turned like the box (DG-31). The first triangle along the step wins, both faces count; its mesh decides where the damage goes (DG-11). *Project:* each mesh uses the smallest nonnegative exponent d whose coordinates fit within 4096 x 2^d units of the unit's origin. Contact is exact on that mesh's 2^d/32-unit grid, with a tree of Q24 boxes; d=0 retains the existing 1/32-unit contact, fraction and tie rules. The former 4096-unit geometry refusal is a harmful project deviation for larger authored content; it is replaced by the inclusive +/-2^18-unit geometry safety cap, explicitly diagnosed with type, mesh and coordinate. This cap remains a project policy, not a sourced retail limit. The exponent is derived metadata, neither serialized nor hashed; admission verifies it against bounds and vertices. A shot may still move at most 4096 units a frame (separate unchanged project guard); on a tie the earlier mesh wins. | research PD-06 (the collided sub-object's name reaches the damage); recording S-43 to S-45 (retail time-to-kill comparison hit log: hits on `SHADOW`, `shield`, `COLLISION`, `RV_NebulonB`, `HP_*_blast`, `HP_*_Coll`) |
| DG-36b | The projectile collection encloses both the parent collision box and the combined collision-mesh bounds, including attached hardpoints. A mesh outside the parent box must still reach the triangle test. The union is conservative: empty space and destroyed attached meshes still fail DG-36/DG-38. The parent box remains the input for the craft sphere and other services. | project; attached-generator geometry observed in the FoC data |
| DG-37 | **The craft sphere.** A type whose `Collision_Box_Modifier` exceeds 1 (every M2 fighter and bomber: 2.0) is also hit, when its meshes are not, by a step whose start, end or midpoint lies strictly closer to the unit's position than the modifier times the largest half extent of its **world box**, but only when the step meets that world box: the collision box (DG-31) turned by the unit and made axis-aligned again, so it grows as the craft turns (a half extent is the sum over the model axes of the rotation's magnitude times that axis's half extent). Such a hit lands at the step's start and on the hull. The debug build tests a unit for a projectile only when the step meets the unit's box in its collision tree, and that box is the object's world bounds: its model's collision bounds turned into the world (retail dogfight outcome comparison); before, the remake tested the sphere wherever the step came near, which made every fighter a target of twice its box's size on all sides. DG-30c records transform-service bounds refresh; the remake commits the moved frame's boxes before projectile queries (DG-30f). | debug build (retail dogfight outcome comparison: the tree's box test, the world bounds); data |
| DG-38 | **Which meshes collide.** The mesh named `shield` (ASCII case ignored) collides only with a projectile that does shield damage (`Projectile_Does_Shield_Damage`), and only while the unit's shield is above zero and neither the depletion effect (DG-09) nor an ion storm runs: the lasers of S-45 hit it 219 times with the Nebulon-B's shield up and once after it fell, the torpedoes and missiles never. So a shield that has recharged up to `Depleted_Shield_Regen_Cap` inside the depletion effect lets a shot pass to the hull or hardpoint mesh behind it, and catches shots again once the effect ends (BP-19). The meshes of a hardpoint's attached model stop colliding once that hardpoint is destroyed: in S-45 and S-49 no hit met a destroyed hardpoint's `HP_*_Coll` after its death frame. Identifying the shield mesh by name is **unverified** (the debug build keeps a shield sub-object index whose source was not traced); every M2 model with a shield mesh names it `shield`. | recording S-45, S-49 (retail time-to-kill comparison (legacy EAWR-536) hit log); debug build BP-19 and WCC-47 (the depletion and ion-storm conditions) |

### Missiles

| Rule | Behaviour | Source |
|---|---|---|
| MS-01 | A projectile whose `Projectile_Category` is `MISSILE` homes on the unit it was fired at. In M2 these are `Proj_Ship_Concussion_Missile` (the stations' and the Acclamator's missile hardpoints, 7 units per frame) and `Proj_Ship_Proton_Torpedo` (the Y-wing's and the TIE bomber's torpedoes, and as its variant `Proj_Ship_Proton_Torpedo_Light` the Acclamator's, 5 units per frame). Each turns at most `Max_Rate_Of_Turn` degrees a frame: 3.0 for both, with no space speed multiplier on a projectile's turn rate. All other M2 projectiles are lasers and fly straight (DG-22). | research PD-30, PD-31; data |
| MS-02 | At launch a missile faces the shot's aim point after scatter (DG-24) and holds the unit it was fired at and the hardpoint it aimed at. A facing is a yaw from the planar direction and a pitch from the height over the planar distance. | research PD-32 |
| MS-03 | Each frame a missile that holds its target steers toward its aimed hardpoint's current position, or toward the target's position when it aimed at no hardpoint. It adds its scatter: the shot's scattered aim point less its led point (W-10), which it keeps in the target's frame so that the scatter turns with the target. The scatter is added only when all three of its parts are nonzero. A missile steers at the point itself: FoC works out an intercept point for it but does not use it. | research PD-31, PD-32 |
| MS-04 | It turns toward that point the short way, by at most its turn rate in yaw and, separately, in pitch, then moves `Max_Speed` along its new facing. Its speed stays `Max_Speed` unless its type authors a non-zero `Projectile_Acceleration_Per_Frame`, which changes the speed each frame before the move (WPJ-08). | research PD-31; debug build EWP-01 |
| MS-05 | When its target leaves the session (it dies or is removed), a missile drops the target and flies on along its last facing. It never takes another target. FoC's search for a new one finds nothing: the M2 missiles author `Projectile_Max_Scan_Range` 0, and the search starts its best distance at zero, so it cannot pick a unit even with a range. A target under sensor jamming also sends a missile straight; no M2 unit jams. | research PD-31, PD-33 |
| MS-06 | Hits, travel and expiry are those of every projectile (DG-23, DG-30 to DG-34): it hits the first hostile unit in its path, and it counts its speed as travel each frame, so a missile that has to turn runs out of travel sooner. | research PD-12, PD-31 |
| MS-07 | *Project:* the facing is computed in Q24 (DP-02); the target fallback is its position plus its type's `Ranged_Target_Z_Adjust` in world Z (WWP-64/72); a missile keeps steering at a hardpoint that has been destroyed while its unit lives, as FoC keeps the hardpoint. | project |

### Project choices

| Rule | Choice |
|---|---|
| DP-01 | The flight is one partitioned phase, `projectiles` ([phase map](../simulation.md#phase-map)); each projectile reads the targeting phase's immutable world view and writes only its own slot. The serial commit applies the hits in ascending projectile ID, then this frame's shots join as new projectiles in event order. |
| DP-02 | Arithmetic is Q24 with one rounding per operation ([fixed-point](../fixed-point.md)); retail computes in binary32. The spline is evaluated in Q24 too, within 2^-20 of retail's values. Retail's float rounding also leaks about 6e-5 of each absorbed hit to the hull (S-15: 749.99994 after the first hits); the remake does not. |
| DP-03 | Model points of the combat table (hardpoints, fire bones, target bones, the collision box) take FoC's +90 degree model turn, as the viewer does; before the projectile, damage and shield resolution work the table used raw model space. |
| DP-04 | A decimal time converted to whole frames (recharge, pulse delay) no longer loses a frame to Q24 rounding: 0.2 s × 30 is 6 frames, as retail's binary32 gives and S-15's shots are spaced. |
| DP-06 | The ion stun (ion weapons, energy drain and stun) applies in the serial hit commit, in ascending projectile ID like every hit (DP-01); the stun's end and the replan it causes are serviced in the partitioned `abilities` phase of the tick, each unit in its own slot. The stun's cuts are Q24 fractions; the stunned recharge and pulse counts are rounded exactly as retail's binary32 `+ 0.5` truncation for every M2 value. |
| DP-05 | DG-05's two gates are read once, at the shot: the shooter's flag from its durability profile and the projectile's internal-damage-type flag from its shot profile, both carried on the in-flight projectile to the hit that resolves it. Retail re-reads the shooter's live flag at the hit; no M2 ability changes the flag ([space abilities](space-abilities.md) AB-25), so no M2 shooter's flag ever changes between its shot and its hit, and the two are equivalent for M2. |

## Cases

`tests/replay/damage_shields_tests.cpp`, `damage_hits_tests.cpp` and `damage_missile_tests.cpp`
check the rules on a small table with FoC's constants. The runner in `damage_tests.cpp`
(`tactical_damage_contracts`) replays a 30-unit battle with 1, 2, 4, 8 and hardware workers, a scrambled
storage order and a written and parsed replay against `tactical-damage.hashes.csv`.

| Case | Input | Expected |
|---|---|---|
| DC-01 | The curve at 0, 1, 2, 4, 5, 8, 9, 27, 30, 36, 45 and 60 frames | 0.6, 0.61307, 0.626, 0.65082, 0.66242, 0.69222, 0.7, 0.9, 1.0, 1.13871, 1.18061, 1.0 (DG-05; the S-15 hit sizes) |
| DC-02 | 15 damage of a type with shield armor ×2 and hull armor ×3 on a 100 shield; then 20 on a 10 shield | 30 absorbed, hull untouched; then 10 absorbed, 15 left, 45 on the hull and the shield depleted (DG-06, DG-07, DG-10) |
| DC-03 | A hit during the depletion effect; a projectile without shield damage; one without hitpoint damage | Nothing absorbed; the shield passed; the shield stripped, the hull untouched (DG-06, DG-09, DG-10) |
| DC-04 | Scripted 40, then 160, on a hardpoint of a 100 shield | Shield 60, the hardpoint untouched; then the shield empty and the hardpoint destroyed (DG-20, DG-11) |
| DC-04b | The same scripted 40 and 70 with a table whose default damage type multiplies 2 against the shield armor | Shield 20 and the hardpoint untouched; then the shield empty and 20 (140 less 100, divided by 2) on the hardpoint (DG-20, WCC-46, WCC-49) |
| DC-05 | Recharges: normal, near the maximum, depleted at 100 and recharged at 180 and 250; a station with one of two generators, then none | +10, capped; 0.25, still depleted at 249 and not at 250, then 10.25; +5; zero for good (DG-13 to DG-17) |
| DC-06 | Segments against a box, straight and turned a quarter | The entry fraction; misses short and beside; 0 from inside (DG-31) |
| DC-07 | Fixture DG-F1, shield loss: a laser 300 units from a shielded frigate | The shield falls and the hull holds; once the shield is gone the hull falls |
| DC-08 | Fixture DG-F2, a hit destroying a hardpoint: the same laser against an unshielded corvette aiming at its destroyable hardpoint | The hardpoint is destroyed; the hull stays whole (DG-11, HD-02) |
| DC-09 | Fixture DG-F3, out-of-range miss: the projectile travels 200, the target is 300 away | No hit; the target unharmed (DG-33) |
| DC-10 | A hostile station in the path to the frigate; a friendly unit beside it | The station takes the hits, the frigate none, the friend none (DG-32) |
| DC-11 | Travel 210 at 25 per frame (the last step spans 200 to 225), a station face at 195, 215 and 235 | Hit, hit (the last step, past the range), never hit (DG-33) |
| DC-12 | The largest validated hit: damage 2^20 through curve values and armor multipliers of 256 (the bound), on a shielded and an unshielded unit; a multiplier or curve value above 256 | Both units destroyed, no arithmetic failure (every product stays within Q24: at most 2^36); the tables above the bound are rejected. FoC authors at most 10 and 1. A curve 0, 256, 256, 0 at whole seconds (the spline peaks near 294) gives 256 at 45 frames; points a raw step apart are rejected (the spline would overflow). |
| DC-13 | 10 damage with hull armor ×3 on an unshielded unit, out of combat (defense -1), then in combat; scripted 10 out of combat | 60, then 30; the scripted 10 unscaled (DG-26) |
| DC-14 | Both DG-05 gates on, then the shooter's flag off, then a non-misc internal damage type; an ungated hit between two gated ones; a DG-05-gated-off hit that is also out of combat (DG-26) | Both on: a never-hit-before hit at factor 1 starts the timer, a same-frame repeat gets 0.6; either gate off: every hit is full damage and the timer never starts; an ungated hit between two gated ones does not move the timer; DG-26's out-of-combat factor still applies on the gate-skipped hit (diminishing-firepower gates) |
| DC-15 | A POWERED frigate (pool 300, refresh 100): a refill from 250; shield recharges of 10 from a pool of 60, then of 10; a rise capped at 2 from a pool of 10; shots of 10 and 5 from a pool of 10; an unpowered frigate | Full at 300; the first costs 50, the second is skipped; the capped rise costs the whole 10; the first shot fires and empties the pool, the second does not; the unpowered frigate recharges free and never fires a shot that costs energy (EN-01, EN-02, EN-04, EN-05) |
| DC-16 | A powered shooter whose object weapon costs 40 a shot from a pool of 100 with no refill; the same shooter unpowered; a hardpoint laser on a pool of 1 | Two shots, then none, 20 left; none; the laser keeps firing and the pool keeps 1 (EN-05, EN-06) |
| DC-17 | Six powered frigates that lose 50 shield at tick 0 | Each regains it in 5 recharges 90 frames apart, the first within 90 frames, on more than one phase; each pool refills on a 150-frame phase (DG-13, EN-02) |
| DC-18 | A missile battery (7 units per frame, 3 degrees a frame, one shot a second) against a corvette 600 units ahead crawling sideways at 3 units per frame and turning back every 60 frames; the same shots without homing | Every missile turns at most 3 degrees a frame in yaw and pitch and at least half hit (7 of 10); the straight shots, which lead only the corvette's last move (W-10), hit none (MS-01 to MS-04) |
| DC-19 | A missile in flight whose corvette is removed, a hostile frigate off its bow | It drops the target and flies on with an unchanged facing and step, and never turns to the frigate (MS-05) |
| DC-20 | The DC battle's shooters carry a missile battery on a second hardpoint | 1, 2, 4, 8 and hardware workers, scrambled storage and a written-and-parsed replay give the pinned hashes (MS-01 to MS-06, DP-01) |
| DC-21 | hardpoint-directed damage routing: a corvette whose hull plate stands in front of its hardpoint plate; every shot aims at the hardpoint. Again without the aimed route (the retail time-to-kill comparison rule alone) | The hardpoint takes every hit and the hull none until it is destroyed; then the shots aim at the hull and wear it down. Without the route the hull plate takes the first hits and the hardpoint none (DG-39, DG-11). The three exceptions: shots under way when the hardpoint is destroyed hit the unit and damage nothing; a shot routed to a hardpoint that cannot be destroyed damages the hull, not the hardpoint whose mesh it met; a shot that meets another unit damages the mesh it met there |

`tests/replay/ion_tests.cpp` (`tactical_ion_contracts`) checks the ion rules (ion weapons, energy drain and stun):

| Case | Input | Expected |
|---|---|---|
| IC-01 | 15 ion damage (x2 on the shield armor, drain, no hull) on a powered frigate: shield 100, then 10, then depleted, then a pool of 20; an unpowered frigate with a bare shield; an unshielded powered corvette; a laser; scripted damage | 30 absorbed and nothing drained; 10 absorbed and 20 drained; 30 drained; 20 drained and the pool empty; nothing lost; 30 drained; the laser drains nothing and does its 15 to the hull; scripted damage never drains (EN-07) |
| IC-02 | Stuns of 30 frames at frames 100, 110, 160 (stacking) and 110 (not); recharges, pulse counts and gaps at rates 0.5, 0.3, 0 and 1; `DEFEND` under a stun | Ends 130, 160, 190 and 140; 90 becomes 180, 7 becomes 14, 10 at 0.3 becomes 33; five shots become three, two and one become one; a gap of 6 becomes 12, 0 at rate 0; `DEFEND` refused (IS-03, IS-04, IS-06, AB-14) |
| IC-03 | An ion cannon (one stunning shot a second) against a frigate that fires back, and the same cannon without the stun | The frigate is stunned for more than 100 of 300 ticks, never with more than 60 frames left, and fires fewer shots; the drain-only frigate's pool falls and its hull stays whole; every tick's hashes match at 1, 2, 4 and 8 workers (IS-03, IS-04, IS-06, EN-07, DP-06) |
| IC-04 | The same cannon against a corvette crawling at 3 units a frame, and without the stun; the stunned corvette then ordered to move again while stunned | Its move under way keeps 3 units a frame while stunned, like the unstunned one; the move ordered while stunned goes at most 1.5 (IS-05) |

The headless duel S-15 (`sim_headless --scenario`, Nebulon-B against Tartan, 800 units apart):
FoC's Nebulon-B wins at tick 805; the remake's at tick 718 (−11 %), the Tartan's shield emptying at
615 against 698. The recorded frigate keeps at least 292 shield (it also runs `DEFEND`, G-D7); the
remake's at least 167. Before the per-unit recharge-phase change the remake's Tartan died at 713 and its
shield emptied at 607; the energy pool changes neither (EN-04: both ships' pools cover their
shields). `fidelity_duel_scenario_trace` holds the death and the empty shield within 15 % of the
recording. G-D6 explains the rest.

### Current time-to-kill comparison

The installed-game `test_ttk_traces.py` run on 2026-10-05, based on `cb980a98`,
passes its existing gates. These are logical ticks at 30 ticks per second; the retail
ranges retain both recorded seeds. Targets in these cases hold fire and remain damageable.

| Scenario | Event | Remake tick | Retail ticks | Remaining difference |
|---|---|---:|---:|---|
| S-45, Acclamator against Nebulon-B | Shield empty | 1210 | 1032–1122 | 7.8% after the latest recorded tick; inside the existing 15% gate |
| S-45, Acclamator against Nebulon-B | Hull destroyed | 1585 | 1522–1564 | 21–63 ticks later; inside the existing 15% gate |
| S-48, Y-wing against Tartan | Hull destroyed | 1272 | 1374 | 102 ticks (7.4%) earlier; informational comparison, tracked on the fidelity list |

S-45 fires 462 shots and lands 419 hits; S-48 fires 24 shots and lands 23 hits.
S-45's measured direct hull loss beyond the hardpoint coupling remains zero (DG-39).
The earlier S-45 shield tick 1252, long hull delay and S-48 hull tick 915 are stale;
they are not the current result. These remaining timing differences are recorded in the
[space-skirmish fidelity list](../../plan/phase-2/README.md); no threshold is widened.

### Tags near DG-39 not wired

- `Projectile_Damages_Random_Hard_Points`: applied, WAD-27 (area-damage walk). The direct hit and every blast share take a random live destroyable hardpoint's collision-mesh route instead of the supplied one. Only the Hypervelocity Gun projectile authors it in the stock data; it is fired by the planetary special weapon of that name.
- `Projectile_Damage_Delay`: damage that lands later through a delayed-damage path with the mesh name (PD-35). No M2 projectile authors a delay.
- On land, a shot not aimed at a hardpoint is routed to the target's hardpoint nearest the shooter (PD-34): land-only.
- The lucky-shot ability's hull-to-hardpoint switch (PD-34): no M2 unit has the ability.

## Unknowns

| Gate | Unknown | Effect |
|---|---|---|
| G-D1 | Resolved by retail time-to-kill comparison (DG-36 to DG-38) and hardpoint-directed damage routing (DG-39): projectiles meet the collision meshes of the unit and of its hardpoints' attached models; the aimed hardpoint, else the mesh met, decides the hardpoint. The persistent first-contact owner-tree order and bounds notifications are sourced by DG-30a to DG-30e. Still approximate: ordered frame commits and equal-centre split ties (DG-30f), and the grid of 1/32 unit. | Individual hits can land a frame or a mesh apart from retail. |
| G-D2 | The order of the energy and shield recharges within one frame is a project choice (EN-03). Ability multipliers on the pool, ion drain and temporary engine disable are modelled (AB-23, EN-07 to EN-09). Exact movement-replan latency after temporary engine loss/recovery remains unverified. | The starting fleet and station ions do not request engine disable. B-wing and TIE Defender small-ion shots use their authored 20-second deadline; capital move changes follow the remake's existing command/tracking phase. |
| G-D8 | Whether a stun slows acceleration and deceleration (IS-05) and the object weapon (IS-06), and radius stuns (IS-08). | They do not arise in M2. |
| G-D9 | A retail recording (ion weapons, energy drain and stun) shows a Y-wing ion shot at a Tartan cruising under a move order. Three override bolts land on its shield (the first takes 50), and the Tartan shows a blue electric effect for about three seconds, matching three stacked one-second stuns. Its speed stays exactly the same, frame by frame. So FoC's cut did not reach that move under way, although TURBO does reach one (AB-24, S-17). Whether a move ordered during a stun is cut, and for how long, was not recorded. | The remake cuts only a move planned while stunned (IS-05). The committed scenario S-52 stages the same shot, and its trace test checks the first hit and the unchanged cruise. |
| G-D5 | Resolved for the object weapon's scatter rows by retail dogfight outcome comparison (DG-24). The fixed scatter radius the same routine reads first, `Targeting_Fire_Inaccuracy_Fixed_Radius`, is applied to space bodies (DG-24, debug build and a retail recording of the Broadside's blast points); the land bodies that author it do not read it yet (combat tag support (legacy EAWR-650)). The height adjustment of a missile's target point is implemented (MS-07, WWP-64/72). Rocket, bomb and grenade paths are not modelled (no M2 weapon fires one). | Small: M2 missiles aim at hardpoints or unit centres. |
| G-D6 | Resolved by retail time-to-kill comparison: the lost shots were the scatter (doubled in space, DG-24) against the real meshes (DG-36), which the remake's one box per type caught. S-15 and the time-to-kill matchups S-43 to S-50 now compare in `fidelity_duel_scenario_trace` and `fidelity_ttk_scenario_traces`. | See tests/fidelity/README.md. |
| G-D7 | The Nebulon-B's `ObjectScript_PowerToShields` Lua activates `DEFEND` for an owner that is not human whenever its rate of damage taken exceeds 20 and the ability is ready (for a human owner, only with autofire on). In S-15 the quick-loaded Rebel owner is not human: after the 400-point scripted hit at tick 500 the frigate's shield regains 50 every 9 ticks from tick 530, which is `DEFEND`'s `SHIELD_REGEN_INTERVAL_MULTIPLIER` 0.10 on its 90-frame recharge (recording S-15; data). `DEFEND` leaves the frigate's weapons as they are (`WEAPON_DELAY_MULTIPLIER` 1.0), so it does not move the Tartan's death. | Modelled since the space ability implementation work ([space abilities](space-abilities.md) AB-41 to AB-43). The remake's Tartan puts about 21 damage a second on the frigate from tick 51, where the recorded one puts about 8 every 90 frames, so the remake's frigate switches `DEFEND` on at tick 60 instead of 529 (AB-U1). |

The project collision budget **DG-36a** counts admitted meshes, visited tree boxes and
exact triangle tests using optional caller-owned counters, outside canonical state.
The deterministic 400-query, 400-triangle grid in `damage_hits_tests.cpp` must match
brute-force contact results while visiting at most 40,000 boxes and testing at most
20,000 triangles (a linear scan would test 160,000). A segment missing the mesh root
box tests no triangles; a disabled mesh performs no box or triangle work.
The production projectile path also exposes these optional counters. A second
400-query budget uses 32 separated meshes: 100 contacts, 100 misses between mesh
roots, and 200 misses of the combined mesh bounds that still enter the projectile
collection. It admits exactly 6,400 meshes, visits at most 6,400 tree boxes and
tests at most 400 triangles; combined-bounds misses admit zero meshes. Removing
the combined-bounds early-out would admit 12,800 meshes and fails this budget.


Shared ability payload resolution follows [heroes WHE-61](walks/heroes.md):
an undefined or omitted spawned-object reference retains that ability and its
siblings in both content-error modes, reports a recoverable diagnostic, skips
creation and retains ordinary recharge, sound and success. Self-destruct keeps
its own countdown and owner death when no explosion can be created. Non-null
malformed payloads and unsupported placement offsets remain refusals.
Beam range follows WHE-58: positive nested ranges are authored distances,
including 500000; zero keeps the ordinary-range fallback. Checked coordinate
subtraction and extent-adjusted comparisons preserve maximum-inclusive and
positive-minimum-exclusive geometry without an arbitrary range ceiling.
