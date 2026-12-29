# Tactical animation inventory

**The most visible gaps are repeated firing poses and missing firing layers.** A stock
stormtrooper can fire many times in one engagement. The land viewer binds only its
first attack variant. An AT-ST has both a movement clip and an authored firing overlay,
but the ordinary land path selects one action. These cases are good first comparisons
because a short exchange can exercise both repeatedly.

This is a static inventory from 24 December 2026. The evidence for playback comes from
[unit animation](unit-animation.md), [land movement](walks/land-animation.md),
[land abilities](walks/land-abilities.md), [build pads](walks/build-pads.md) and
[battle presentation](battle-presentation.md). A clip on disk establishes availability
only. No new side-by-side recordings were made.

## What to compare first

Frequency is an estimate based on the action and the number of candidate definitions.
Counts throughout are in **FoC / Remake 4.0 / Thrawn's Revenge / Awakening of the Rebellion**
order. Counts include inherited variants, templates and non-playable objects. They cannot
be added across profiles or treated as numbers of distinct playable units.

| Rank | Action and sample | What the viewer does | Evidence and next comparison |
| --- | --- | --- | --- |
| 1 | Ordinary land volleys, especially stormtroopers | **Wired wrong.** Of the GroundInfantry definitions, 51 / 226 / 399 / 174 have at least two ATTACK variants. Only the first binds. | UA-02/04. Log successive variant indices during sustained fire (legacy EAWR-11866). |
| 2 | Moving and stationary vehicle fire, including the AT-ST | **Not wired.** 18 / 91 / 11 / 36 GroundVehicle definitions have both an enabled firing overlay and ATTACK. Blending between actions cannot keep a second action running. | UA-04. Compare gun and legs on one shot and the following stride (legacy EAWR-11867). |
| 3 | March, stop and pivot, visible throughout land battles | **Wired, unverified** across the roster. Ordinary stride, start, stop, pre-turn and bike lean have selectors. Reported gait changes and walker discontinuities remain under review. | WLAN-01 to WLAN-13. Compare stride phase across stop and restart (legacy EAWR-11095) and walker turns (legacy EAWR-11841). Flying idle has a separate report (legacy EAWR-10877). |
| 4 | Death following a special hit, particularly crushed infantry | **Partly wired.** Fire, infection ticks, force lightning, whirlwind, eat, crush and creature kills select the corresponding `Death_Clone` entry. Projectile kills such as remote bombs still lack a damage kind. | UA-07 and UA-P1. Compare rifle, fire and lightning kills on the same type with the original (legacy EAWR-11868). |
| 5 | Stationary troops, ships, projectiles and wrecks | **Wired, unverified** for idle variation and effect timing. **Capture verified** for the presence of the corvette explosion and breakup together. UA-R1 to UA-R3 also record differences in burning fragments and smoke. | Compare the first second and the hull at three seconds. Keep wreck lifetime (legacy EAWR-1874) separate from the visibility of individual pieces. |
| 6 | Reinforcement, deployment, unload and garrison | **Wired, unverified** for LAND/TAKEOFF, land deployment and space S-foils. No general door or rope selector found. | Compare the transport touchdown and first passenger separately. Existing unload work (legacy EAWR-10874), AT-AT troop drop and Barrage (legacy EAWR-11249) remain separate. |
| 7 | Construction, sale and power loss | **Wired, unverified** for the child's BUILD and capture TRANS. Tower shutdown and restart are **wired, unverified**. 4 / 4 / 2 / 5 land definitions require power and have both clips. | Compare the pad with its child, then remove and restore power to a tower (legacy EAWR-11869). FC-61 in [frame service](frame-service-schedule.md) covers the power gate. |
| 8 | Ability use and hero attacks, less frequent but conspicuous in close-up | **Not wired** in the ordinary land pose selector for toss, hack, creature or Force sequences. Some action clocks already run. | Follow caster, target and effect separately. Compare the release frame, held loop and return to idle. Existing work covers Force powers (legacy EAWR-3241), creatures (legacy EAWR-3242), throws (legacy EAWR-3243), conversion (legacy EAWR-3244) and hero clash (legacy EAWR-11502) (legacy EAWR-11522). |

## How a request reaches the screen

- **Move and idle.** The land simulation supplies motion state in `land_movement.cpp`.
  `src/presentation/animation/land_locomotion_clips.cpp` selects from it.
  `apps/viewer/src/live_session_land.cpp` maps the choice to the players bound by
  `space_populate_arrivals.cpp`. Walk, crouch, pre-turn, rotation speed and transition
  settings affect that choice. CROUCHTURN assets alone do not prove a separate trigger.
  Space motion in `session_step_movement.cpp` moves the transform. UA-03 rules out
  inferring a missing space MOVE or TURN from the files. Fighter combat idle remains
  a separate question (legacy EAWR-2202).
- **Attack and hardpoints.** The ordinary land path tracks weapon events, ATTACKIDLE
  and a one-shot ATTACK. The stance blend uses a fixed spread per entity. UA-04 leaves
  first-shot timing open. A capital hardpoint shot does not request a hull attack clip.
  `space_populate_animation.cpp` composes turret and barrel rotations with the current
  pose. A hardpoint attachment with its own ALA is a candidate for inspection only.
  `live_session_frame.cpp` separately times the superweapon attack and the super-laser
  layer over idle. Check the authored subindex and the charge-to-fire boundary.
- **Deployment and transport.** The land deployment pose takes priority over firing.
  `live_session_fighters.cpp` binds transport LAND and TAKEOFF and the SPOILER_LOCK pair.
  UA-06 specifies mirroring remaining frames on reversal. Test a rapid toggle before
  claiming parity. A garrison order alone does not establish an OPEN/HOLD/CLOSE sequence.
- **Build and upgrade.** The child BUILD follows the construction deadline. Mesh changes
  follow hull state, and capture uses faction-specific idle and TRANS positions.
  See WBP-13/17/37. PAD_BUILD and PAD_SELL on a parent need an independent comparison.
  No general upgrade clip is established by a model swap.
- **Death and damage.** `live_session_death.cpp` reads the chosen clone's specific type
  and index. Other types can therefore play through this path even without a dedicated
  action selector. A missing index uses an entity-derived variant (UA-P2). A stock
  infantry capture establishes the fall and held pose but cannot distinguish variants.
  Fade duration currently sets the removal deadline (UA-P5). UA-R4/5 distinguish fighter
  explosions and capital wrecks. Do not infer a body flinch from hull damage alone.
- **Abilities.** `session_land_abilities.cpp` uses release frames. WLAB-66 records
  original throw timing. That is evidence for an action clock only. Check Grenade_Toss_Anim,
  Toss_Anim and Shoot_Anim against BOMBTOSS, and Attack_Animation and Target_Grabbed_Animation
  against the creature and victim separately. WLAB-42/44/56/57 cover lightning,
  telekinesis, saber return and reveal. WLAB-64/67/68 cover contamination, hacking and
  repair. Shield_On_Anim and Shield_Off_Anim are candidates for a generator comparison.
- **Effects.** `battle_audio_prepare.cpp` and `battle_audio_events.cpp` resolve
  AnimationSFXMaps rows by clip stem and crossed frame, including land motion and death.
  Check footsteps after changing variant or interrupting a blend. BP-14, BP-76 and BP-78
  distinguish death particles, idle-driven projectile emitters and attack proxies.
  A visible explosion alone says nothing about the owner's clip. No mod sound maps,
  scripts or particle payloads were inspected.

## Census method and limits

The columns use the following file overlays, with the highest layer last.

1. Base EaW and FoC.
2. Stock plus Remake 4.0, Holdouts and the FFT layer (1770851727, 2794270450, 3229239424).
3. Stock plus Thrawn's Revenge (1125571106).
4. Stock plus Awakening of the Rebellion (1397421866).

The scan read XML and model and animation filenames from loose files and archive
indexes. It followed GameObjectFiles and HardPointDataFiles, folded case, kept the
last named definition and applied Variant_Of_Existing_Type recursively for missing
keys. For each Land_Model_Name, Space_Model_Name or Model_To_Attach with an ALO,
it matched the model or animation override basename against the longest matching
type in `include/eawr/presentation/animation/unit_clips.hpp`. A series starts at
00 and stops at the first missing two-digit index (UA-01). A row counts each named
definition once per role, regardless of the number of variants.

This approximation can combine same-named assets in different directories and
overcount inherited definitions. It does not validate skeletons, emulate the full
loader, follow scripted requests or establish whether a unit appears in a match.
XML that could not be parsed was skipped. One listed Remake hardpoint file was
unresolved. Of the listed object and hardpoint files, 1 / 3 / 3 / 0 yielded no
matching named rows. An empty file and a failed parse can both give that result.
The table reports candidates, including props and death clones, even when the
corresponding action is unavailable. A zero is limited to this scan.

### Object roles

Each pair of rows counts definitions with a matching model, then those with at
least one indexed animation. The remaining rows break out selected XML classes
from the animated subset. The XML class is descriptive and does not decide behaviour.

| Role or class | FoC | Remake | TR | AotR |
| --- | ---: | ---: | ---: | ---: |
| Land model | 2022 | 4487 | 10486 | 8268 |
| Land animated | 906 | 2144 | 2323 | 2709 |
| Space model | 878 | 4213 | 4671 | 3956 |
| Space animated | 253 | 567 | 632 | 797 |
| Hardpoint model | 219 | 6329 | 564 | 1623 |
| Hardpoint animated | 0 | 13 | 2 | 10 |
| Land `groundinfantry` | 89 | 545 | 480 | 800 |
| Land `groundvehicle` | 76 | 338 | 171 | 177 |
| Land `indigenous_unit` | 138 | 138 | 100 | 196 |
| Land `transportunit` | 24 | 24 | 214 | 32 |
| Land `herounit` | 31 | 58 | 119 | 24 |
| Land `uniqueunit` | 31 | 39 | 85 | 36 |
| Land `groundstructure` | 49 | 50 | 44 | 47 |
| Land `specialstructure` | 57 | 344 | 156 | 149 |
| Land `groundbuildable` | 116 | 246 | 100 | 135 |
| Land `death_clone` | 0 | 0 | 126 | 0 |
| Land `projectile` | 17 | 24 | 21 | 14 |
| Land `particle` | 3 | 2 | 3 | 3 |
| Space `spaceunit` | 42 | 237 | 33 | 214 |
| Space `uniqueunit` | 42 | 71 | 54 | 58 |
| Space `herounit` | 0 | 0 | 0 | 0 |
| Space `starbase` | 16 | 15 | 0 | 24 |
| Space `spacebuildable` | 19 | 94 | 8 | 60 |
| Space `spaceprop` | 63 | 53 | 0 | 47 |
| Space `death_clone` | 0 | 0 | 161 | 0 |
| Space `projectile` | 12 | 15 | 8 | 3 |
| Space `particle` | 2 | 2 | 2 | 2 |

### XML selectors and timing inputs

Counts are direct named rows containing the tag before inheritance, including
nested ability definitions. Repeated tags on one row count once. Some tags set
speed, blending or effect timing without selecting a new clip.

| Tag | FoC | Remake | TR | AotR |
| --- | ---: | ---: | ---: | ---: |
| `attack_anim_sub_index` | 1 | 2 | 0 | 2 |
| `attack_animation` | 13 | 11 | 21 | 25 |
| `attack_animation_is_overlay` | 7 | 31 | 19 | 30 |
| `attack_animation_speedup` | 13 | 11 | 21 | 25 |
| `attack_animation_subindex` | 6 | 6 | 10 | 9 |
| `cinematic_anim_blend_seconds` | 34 | 34 | 4 | 8 |
| `cinematic_anim_index` | 41 | 41 | 4 | 8 |
| `cinematic_anim_speed` | 34 | 34 | 4 | 8 |
| `crouch_animation_speed` | 17 | 40 | 76 | 67 |
| `deployed_walk_anim_speed` | 1 | 5 | 2 | 5 |
| `deployment_anim_rate` | 7 | 19 | 16 | 18 |
| `faction_anim_subindex` | 4 | 6 | 19 | 4 |
| `grenade_toss_anim` | 3 | 8 | 18 | 0 |
| `has_pre_turn_anim` | 15 | 49 | 60 | 36 |
| `idle_anim_00_rate_mod` | 71 | 614 | 449 | 215 |
| `land_model_anim_override_name` | 27 | 71 | 532 | 195 |
| `locomotor_has_animation_priority` | 7 | 30 | 19 | 29 |
| `loop_idle_anim_00` | 360 | 1166 | 1464 | 539 |
| `movement_animation_speed` | 120 | 203 | 240 | 225 |
| `num_anim_frames` | 2 | 8 | 6 | 3 |
| `pause_during_cinematic_anim` | 33 | 33 | 4 | 8 |
| `presence_induced_animations` | 5 | 5 | 27 | 22 |
| `rotation_animation_speed` | 72 | 99 | 132 | 116 |
| `shield_off_anim` | 4 | 9 | 5 | 6 |
| `shield_on_anim` | 4 | 9 | 5 | 6 |
| `shoot_anim` | 1 | 3 | 0 | 0 |
| `specific_death_anim_index` | 102 | 178 | 260 | 394 |
| `specific_death_anim_type` | 96 | 231 | 273 | 405 |
| `target_grabbed_animation` | 3 | 1 | 6 | 7 |
| `toss_anim` | 4 | 4 | 0 | 0 |
| `tsw_attack_anim_duration_seconds` | 1 | 1 | 1 | 1 |
| `walk_animation_speed` | 26 | 51 | 103 | 78 |

### Clip families by role

Each cell gives FoC / Remake / TR / AotR. A dash means no candidate in any
profile. **Bound** means wired but unverified beyond the narrow captures above.
**Clone** means the specific death type can request the clip, subject to the
damage selection gap. **No selector** means no dedicated ordinary tactical
request was found. This does not cover scripted or cinematic use. The route
column describes the applicable role only, such as land for movement.

| Clip | Land | Space | Hardpoint art | Route |
| --- | --- | --- | --- | --- |
| `IDLE` | 643 / 1576 / 1777 / 2168 | 125 / 232 / 356 / 361 | 0 / 3 / 0 / 7 | Bound |
| `MOVE` | 420 / 1081 / 1117 / 1567 | 2 / 2 / 1 / 10 | — | Bound |
| `TURNL` | 184 / 587 / 770 / 1085 | 2 / 2 / 0 / 1 | — | Bound |
| `TURNR` | 184 / 587 / 770 / 1085 | 2 / 2 / 0 / 1 | — | Bound |
| `ATTACK` | 450 / 1065 / 927 / 1490 | 7 / 38 / 11 / 87 | 0 / 2 / 1 / 3 | Bound, variant and overlay gaps |
| `ATTACKIDLE` | 306 / 757 / 744 / 1297 | 2 / 2 / 0 / 1 | — | Bound |
| `DIE` | 370 / 997 / 1057 / 1447 | 68 / 194 / 164 / 332 | 0 / 2 / 0 / 2 | Clone |
| `TURNL_BEGIN` | 61 / 126 / 135 / 119 | — | — | Bound |
| `TURNL_END` | 61 / 123 / 135 / 119 | — | — | Bound |
| `TURNR_BEGIN` | 61 / 122 / 135 / 119 | — | — | Bound |
| `TURNR_END` | 61 / 123 / 135 / 119 | — | — | Bound |
| `MOVESTART` | 55 / 180 / 148 / 121 | — | — | Bound |
| `MOVE_ENDONE` | 55 / 178 / 148 / 127 | — | — | Bound |
| `MOVE_ENDTWO` | 51 / 118 / 117 / 93 | — | — | Bound |
| `MOVE_ENDTHREE` | 51 / 113 / 103 / 91 | — | — | Bound |
| `MOVE_ENDFOUR` | 14 / 31 / 41 / 19 | — | — | Bound |
| `TURNL_HALF` | 61 / 126 / 126 / 119 | — | — | Bound |
| `TURNL_QUARTER` | 63 / 128 / 131 / 126 | — | — | Bound |
| `TURNR_HALF` | 61 / 126 / 126 / 119 | — | — | Bound |
| `TURNR_QUARTER` | 63 / 128 / 131 / 126 | — | — | Bound |
| `DEPLOY` | 62 / 240 / 165 / 178 | 21 / 87 / 49 / 57 | — | Bound |
| `UNDEPLOY` | 59 / 235 / 163 / 159 | 21 / 87 / 49 / 55 | — | Bound |
| `CINEMATIC` | 130 / 271 / 222 / 365 | 46 / 20 / 57 / 34 | — | Script check needed |
| `BLOCK_BLASTER` | 14 / 21 / 20 / 29 | 2 / 2 / 0 / 0 | — | No selector |
| `REDIRECT_BLASTER` | 14 / 21 / 19 / 29 | 2 / 2 / 0 / 0 | — | No selector |
| `IDLE_BLOCKBLASTER` | 3 / 9 / 3 / 6 | 2 / 2 / 0 / 0 | — | No selector |
| `FW_ATTACK` | 13 / 20 / 33 / 31 | 2 / 2 / 0 / 0 | — | No selector |
| `FW_DIE` | 245 / 558 / 625 / 943 | 0 / 0 / 0 / 1 | — | Clone |
| `FTK_ATTACK` | 13 / 23 / 40 / 52 | 2 / 2 / 0 / 0 | — | No selector |
| `FTK_HOLD` | 13 / 23 / 40 / 52 | 2 / 2 / 0 / 0 | — | No selector |
| `FTK_RELEASE` | 13 / 23 / 40 / 52 | 2 / 2 / 0 / 0 | — | No selector |
| `FTK_DIE` | 12 / 43 / 8 / 11 | — | — | Clone |
| `FB_ATTACK` | 16 / 26 / 182 / 59 | 2 / 2 / 0 / 0 | — | No selector |
| `FB_HOLD` | 16 / 26 / 182 / 59 | 2 / 2 / 0 / 0 | — | No selector |
| `FB_RELEASE` | 16 / 26 / 182 / 59 | 2 / 2 / 0 / 0 | — | No selector |
| `FL_ATTACK` | 12 / 22 / 41 / 31 | 0 / 2 / 0 / 0 | — | Force lightning cast (WLAB-42) |
| `FL_DIE` | 244 / 557 / 623 / 942 | 0 / 0 / 0 / 1 | — | Clone |
| `FORCE_RUN` | 1 / 1 / 2 / 11 | — | — | No selector |
| `LAND` | 297 / 609 / 865 / 1010 | 18 / 14 / 91 / 32 | — | Bound |
| `TAKEOFF` | 63 / 64 / 264 / 62 | 18 / 14 / 91 / 31 | — | Bound |
| `FLAME_ATTACK` | 12 / 15 / 395 / 33 | — | — | No selector |
| `DEMOLITION` | 5 / 14 / 2 / 24 | — | — | No selector |
| `BOMBTOSS` | 10 / 144 / 595 / 426 | — | — | No selector |
| `JUMP` | 8 / 26 / 308 / 22 | — | — | No selector |
| `FLYIDLE` | 8 / 10 / 308 / 11 | — | — | No selector |
| `FLYLAND` | 8 / 22 / 308 / 11 | — | — | No selector |
| `FLYLANDIDLE` | 8 / 10 / 308 / 11 | — | — | No selector |
| `FLYLANDDROP` | 8 / 26 / 308 / 11 | — | — | No selector |
| `HC_WIN` | 4 / 10 / 5 / 12 | 2 / 2 / 0 / 0 | — | No selector |
| `HC_LOSE` | 4 / 10 / 5 / 12 | 2 / 2 / 0 / 0 | — | No selector |
| `HC_DRAW` | 4 / 10 / 5 / 12 | 2 / 2 / 0 / 0 | — | No selector |
| `SHIELD_ON` | 32 / 56 / 18 / 43 | 0 / 0 / 0 / 8 | 0 / 0 / 1 / 0 | No selector |
| `SHIELD_OFF` | 32 / 56 / 18 / 43 | 0 / 0 / 0 / 8 | 0 / 0 / 1 / 0 | No selector |
| `CA_DIE` | 14 / 27 / 27 / 19 | — | — | Clone |
| `DEPLOYED_CA_DIE` | 14 / 24 / 27 / 13 | — | — | Clone |
| `DEPLOYED_DIE` | 14 / 24 / 38 / 13 | — | — | Clone |
| `FIRE_MOVE` | 22 / 23 / 23 / 33 | — | — | No selector |
| `FIRE_DIE` | 22 / 23 / 23 / 33 | — | — | Clone |
| `POUND_ATTACK` | 13 / 13 / 25 / 46 | — | — | No selector |
| `EAT_ATTACK` | 11 / 11 / 16 / 29 | — | — | No selector |
| `EATEN_DIE` | 76 / 386 / 544 / 795 | 0 / 0 / 0 / 1 | — | Clone |
| `WALKMOVE` | 144 / 501 / 543 / 1060 | 2 / 2 / 0 / 1 | — | Bound |
| `CROUCHMOVE` | 109 / 469 / 577 / 883 | 0 / 0 / 0 / 1 | — | Bound |
| `OPEN` | 34 / 81 / 127 / 96 | 0 / 0 / 0 / 6 | — | No selector |
| `HOLD` | 35 / 82 / 143 / 100 | 0 / 0 / 0 / 6 | — | No selector |
| `CLOSE` | 34 / 81 / 127 / 96 | 0 / 0 / 0 / 6 | — | No selector |
| `CROUCHIDLE` | 102 / 480 / 577 / 955 | 0 / 0 / 0 / 1 | — | Bound |
| `CROUCHTURNL` | 102 / 403 / 577 / 845 | 0 / 0 / 0 / 1 | — | No selector |
| `CROUCHTURNR` | 102 / 403 / 577 / 845 | 0 / 0 / 0 / 1 | — | No selector |
| `BUILD` | 278 / 639 / 510 / 513 | 16 / 87 / 17 / 90 | 0 / 10 / 1 / 3 | Bound |
| `TRANS` | 7 / 13 / 13 / 37 | 0 / 20 / 0 / 0 | — | Bound |
| `SELF_DESTRUCT` | 4 / 6 / 1 / 4 | — | — | No selector |
| `ATTENTION` | 33 / 260 / 419 / 694 | 0 / 0 / 0 / 1 | — | No selector |
| `CELEBRATE` | 120 / 415 / 568 / 876 | 0 / 0 / 0 / 1 | — | No selector |
| `FLINCHL` | 82 / 382 / 96 / 788 | 0 / 0 / 0 / 1 | — | No selector |
| `FLINCHR` | 82 / 382 / 96 / 788 | 0 / 0 / 0 / 1 | — | No selector |
| `FLINCHF` | 82 / 382 / 96 / 788 | 0 / 0 / 0 / 1 | — | No selector |
| `FLINCHB` | 82 / 382 / 96 / 788 | 0 / 0 / 0 / 1 | — | No selector |
| `ATTACKFLINCHL` | 82 / 382 / 96 / 784 | 0 / 0 / 0 / 1 | — | No selector |
| `ATTACKFLINCHR` | 82 / 382 / 96 / 784 | 0 / 0 / 0 / 1 | — | No selector |
| `ATTACKFLINCHF` | 82 / 382 / 96 / 784 | 0 / 0 / 0 / 1 | — | No selector |
| `ATTACKFLINCHB` | 82 / 374 / 96 / 780 | 0 / 0 / 0 / 1 | — | No selector |
| `TALK` | 112 / 422 / 551 / 811 | 2 / 2 / 0 / 1 | — | No selector |
| `TALKGESTURE` | 96 / 393 / 524 / 769 | 2 / 2 / 0 / 1 | — | No selector |
| `HACKING` | 1 / 82 / 148 / 372 | — | — | Hack cast (WLAB-67) |
| `REPAIRING` | 1 / 1 / 3 / 11 | — | — | Repair cast (WLAB-68) |
| `CHOKE` | 3 / 9 / 5 / 6 | 2 / 2 / 0 / 0 | — | No selector |
| `CHOKEDEATH` | 24 / 262 / 390 / 681 | 0 / 0 / 0 / 1 | — | Clone |
| `TROOPDROP` | 14 / 30 / 35 / 13 | — | — | No selector |
| `ROPESLIDE` | 23 / 249 / 541 / 677 | 0 / 0 / 0 / 1 | — | No selector |
| `ROPELAND` | 23 / 249 / 541 / 677 | 0 / 0 / 0 / 1 | — | No selector |
| `ROPE_DROP` | 14 / 30 / 35 / 13 | — | — | No selector |
| `ROPE_LIFT` | 14 / 30 / 35 / 13 | — | — | No selector |
| `ALARM` | 0 / 0 / 4 / 8 | 8 / 9 / 2 / 9 | — | No selector |
| `WARNING` | 9 / 9 / 13 / 23 | 8 / 9 / 2 / 9 | — | No selector |
| `CRUSHED` | 101 / 439 / 568 / 843 | 0 / 0 / 0 / 1 | — | Clone |
| `POWERDOWN` | 20 / 32 / 17 / 27 | 0 / 0 / 0 / 4 | — | Tower without base power (UA-05) |
| `POWERUP` | 20 / 32 / 17 / 27 | 0 / 0 / 0 / 4 | — | Tower without base power (UA-05) |
| `SPINMOVE` | 1 / 20 / 575 / 40 | 0 / 2 / 0 / 0 | — | No selector |
| `FORCE_REVEAL_BEGIN` | 1 / 2 / 17 / 10 | — | — | No selector |
| `FORCE_REVEAL_LOOP` | 1 / 2 / 17 / 10 | — | — | No selector |
| `FORCE_REVEAL_END` | 1 / 2 / 17 / 10 | — | — | No selector |
| `SWORD_THROW` | 1 / 12 / 16 / 16 | 0 / 2 / 0 / 0 | — | No selector |
| `SWORD_CONTROL` | 1 / 12 / 16 / 16 | 0 / 2 / 0 / 0 | — | No selector |
| `SWORD_CATCH` | 1 / 12 / 16 / 16 | 0 / 2 / 0 / 0 | — | No selector |
| `SWORDSPIN` | 2 / 2 / 2 / 19 | — | — | No selector |
| `CONTAMINATE_ATTACK` | 1 / 3 / 0 / 8 | — | — | No selector |
| `CONTAIMINATE_LOOP` | 1 / 3 / 0 / 8 | — | — | No selector |
| `CONTAMINATE_RELEASE` | 1 / 3 / 0 / 8 | — | — | No selector |
| `WALK` | 4 / 11 / 20 / 10 | — | — | No selector |
| `PAD_BUILD` | 8 / 8 / 0 / 9 | — | — | No selector |
| `PAD_SELL` | 8 / 8 / 0 / 9 | — | — | No selector |
| `HEAL` | 12 / 16 / 12 / 12 | — | — | No selector |

The remaining six table entries had no matching indexed series on a referenced
model in this scan. They were `SPACE_IDLE`, `ROTATE`, `SPECIAL_A`, `SPECIAL_B`,
`SPECIAL_C` and `TALKQUESTION`. In particular, ordinary IDLE is present on space
models even though SPACE_IDLE did not match.
