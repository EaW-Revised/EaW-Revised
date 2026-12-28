# Keyboard map

Status: rules for the key-map work (legacy EAWR-9031). Built: the key-map model (`key_map.hpp`), its battle consumers
(select all, the control groups, the OR-01 order keys, the tactical overview, the interface toggle and the CBA-10 ability keys read the player's
map through `effective_key`, so a rebound command answers on its new chord only and an unbound one on none) and the
editable keyboard pages: every row whose command has a consumer that reads the map can be rebound (click or Enter, then the
key), and Restore and the Accept gate work. The camera scroll rows (69..72) rebind too (KM-B6); rows without a consumer stay
disabled. A disabled row shows the key it has with the reason as its tooltip, one with no key says "Not available" in its own box, and an editable row reads at the full text colour although it is a read-only box that arms on a click. Page 1 has the
"Import from game" button (section 5). The index table in section 2 is checked against the JSON by the
`ui_key_map_table_fresh` test, together with the generated rows.
Related: [settings](ui-settings.md) (ST-K1, ST-K2, ST-K3, SH-01), [menu screens](menu-screens.md) (MNU-14),
[player profile](player-profile.md). The machine-readable table is
[keyboard-map-table.json](keyboard-map-table.json).

Evidence is observed stored data, the effective GUIDIALOGS RC and project tables that already cite the
debug build. Nothing here quotes original code, names or addresses. Rows tagged **dbg** were confirmed
against the debug build on 2026-12-01 (query ids GQ-9031-A..E, listed under "Debug-build confirm" below):
their default, their editor row and what the key does in retail.

## 1. Where retail keeps the map

| Rule | Behaviour | Source |
|---|---|---|
| KM-S1 | FoC keeps one key map per player profile in the registry, beside the volumes and video options: `HKCU\Software\Petroglyph\StarWars FOC\Profiles\Profile<CurrentProfile>\Player`. `KeySettingsCount` (DWORD) is the entry count, 153 on FoC. Entry *i* is `KeySettingKeycode<i>` (DWORD, a Windows virtual-key code) and `KeySettingModifier<i>` (DWORD: 0 none, 1 Shift, 2 Ctrl, 3 Alt). One modifier per entry: retail has no two-modifier chords. There is no key file. | registry observation |
| KM-S2 | EaW keeps its own map of 119 entries under `...\StarWars\Profiles\Profile<n>\Player`. Its entries 0..22 equal FoC 0..22, 66..88 equal FoC 67..89 and 89..118 equal FoC 123..152 (same keys); its 23..65 are the EaW ability rows. FoC added the attack-move entry (23) and the Alt ability block (90..122). | registry observation |
| KM-S3 | Mods do not ship bindings. The defaults come from the executable; stock and Remake 4.0 data carry no key-map file. A mod can change only the editor pages (RC rows, labels, layout). | effective data |
| KM-S4 | One profile serves every mod: the `Profiles` root is a fixed path in the executable, the profile is chosen by `CurrentProfile` only, and the key map is read from and written to that profile's `Player` key. Nothing in the path depends on the mod, so every mod launch reads and writes the same map. | registry observation; debug build (GQ-9031-E) |
| KM-S5 | Retail reading the map: it first builds the defaults, then reads `KeySettingsCount` (capped at 153) entries. Indices past the stored count keep their default; an entry whose keycode value is absent reads as unbound. In play, a key press is matched against the entries in index order and the first match wins: an unmodified entry matches only when no modifier is held, a Shift/Ctrl/Alt entry when that modifier is held. So when two commands share a chord, only the lower index fires. | debug build (GQ-9031-A, GQ-9031-B) |

## 2. The index table

| Rule | Behaviour | Source |
|---|---|---|
| KM-T1 | The entry index is the command. The defaults below are the values an untouched FoC profile stores; they equal every default the project already sourced (CBA-10, G-1, ST-K1, ST-K3). | registry observation; CBA-10; G-1; ST-K3 |
| KM-T2 | Indices 0..122 follow the keyboard page rows: page 1 (0..23), page 2 (24..45), page 3 (46..66), page 4 (67..89), page 5 (90..122); in each page the left column top to bottom, then the right column. The one exception is attack-move: FoC drew its row in the right column of page 1 but appended its entry after the EaW rows (index 23). | RC; registry observation |
| KM-T3 | The RC has 123 key rows, one per index 0..122. A plain count of `IDC_EDIT_` gadgets gives 124 because `IDC_EDIT_IP` (the network address box) shares the prefix; it is not a key row. Consumers select key rows by the five keyboard pages, never by the prefix alone. | RC |
| KM-T4 | Indices 123..152 have no editor row: digits 1..9, 0 with Ctrl (123..132: assign the selection to the group), Shift (133..142: add the group to the selection) and Alt (143..152: add the selection to the group). The names follow G-1 and the debug build (GQ-9031-A, GQ-9031-B): the three blocks run group 1..9 then group 0, and each entry does what its name says. | registry observation; G-1; debug build |
| KM-T5 | The ability rows 24..66 and 90..122 match the 72 CBA-10 rows in CBA-10's order. Four indices have no CBA-10 ability: 40 (`MAGNEPULSE_SHOT`, Ctrl+U), 56 (`DESTROY_PLANET`, Shift+D), 96 (`FORCE_PROTECT`, Alt+Z), 113 (`CONTAMINATE`, Alt+-). They keep their default and stay without a consumer. Index 37's row is `SYSTEM_CONTROL` and it presses the `LURE` ability, the same ability as index 52 (`LURE_FIGHTERS`), as CBA-10 says (GQ-9031-B). In retail 40 presses the lobbed super-weapon ability, 56 fires the Death Star (not an ability button), 96 the targeted invulnerability ability and 113 the radioactive contaminate ability. | CBA-10; RC; debug build |
| KM-T6 | Index 11 is `SELECT_LIKE`, default Ctrl+Q, and it is a live retail command (GQ-9031-B): in tactical play, if the unit under the cursor is the player's own, it selects every unit of that type on screen. SH-01's project default Select own units is also Ctrl+Q, so our default already shadows a retail chord. Rule (PW decision 2026-12-01): a retail row with no consumer in our game reserves nothing (KM-B3). This build has no `SELECT_LIKE` consumer, so the row does not reserve Ctrl+Q and SH-01's default Ctrl+Q stays valid; derived reservations skip rows without a consumer. The PR that gives `SELECT_LIKE` a consumer resolves the clash in that PR: the project binding keeps Ctrl+Q (as KM-I6 does on import), and the `SELECT_LIKE` row shows unbound with the reason, computed from the live SH-01 binding (for example "Ctrl+Q kept by Select own units"). | registry observation; RC; SH-01; PW decision |

Table (also in [keyboard-map-table.json](keyboard-map-table.json), which adds the virtual-key code and
modifier per entry and the EaW entries). "Our command" names the project consumer that reads the key
today: G-1 groups, OR-01 orders, select all, tactical overview, interface toggle, ST-K3 camera, or the CBA-10 ability. Evidence
tags: registry (KM-T1), rc (KM-T2), ab10 (CBA-10), st-k (ST-K1/ST-K3), g-1 (G-1), dbg (debug-build
confirm, GQ-9031-A..C; see below the table).

| Index | Default | Row (`IDC_EDIT_` +) | Page | Our command / CBA-10 | Evidence |
|---|---|---|---|---|---|
| 0 | 1 | GROUP_1_SELECT | 1 | G-1 | registry, rc, g-1 |
| 1 | 2 | GROUP_2_SELECT | 1 | G-1 | registry, rc, g-1 |
| 2 | 3 | GROUP_3_SELECT | 1 | G-1 | registry, rc, g-1 |
| 3 | 4 | GROUP_4_SELECT | 1 | G-1 | registry, rc, g-1 |
| 4 | 5 | GROUP_5_SELECT | 1 | G-1 | registry, rc, g-1 |
| 5 | 6 | GROUP_6_SELECT | 1 | G-1 | registry, rc, g-1 |
| 6 | 7 | GROUP_7_SELECT | 1 | G-1 | registry, rc, g-1 |
| 7 | 8 | GROUP_8_SELECT | 1 | G-1 | registry, rc, g-1 |
| 8 | 9 | GROUP_9_SELECT | 1 | G-1 | registry, rc, g-1 |
| 9 | 0 | GROUP_0_SELECT | 1 | G-1 | registry, rc, g-1 |
| 10 | Ctrl+A | SELECT_ALL | 1 | select all | registry, rc, st-k |
| 11 | Ctrl+Q | SELECT_LIKE | 1 | none yet | registry, rc, dbg |
| 12 | F | NEXT_UNIT | 1 | WGUI-146 next planet | registry, rc, dbg |
| 13 | D | PREV_UNIT | 1 | WGUI-146 previous planet | registry, rc, st-k |
| 14 | G | GUARD | 1 | OR-01 | registry, rc, st-k |
| 15 | A | ATTACK | 1 | OR-01 | registry, rc, st-k |
| 16 | S | STOP | 1 | OR-01 | registry, rc, st-k |
| 17 | M | MOVE | 1 | OR-01 | registry, rc, st-k |
| 18 | W | WAYPOINT | 1 | OR-01 | registry, rc, st-k |
| 19 | E | RETREAT | 1 | none yet | registry, rc, dbg |
| 20 | R | REINFORCE | 1 | PU-70 reinforcements | registry, rc, dbg |
| 21 | B | PLACE_BEACON | 1 | HCB-12a | registry, rc, dbg |
| 22 | Ctrl+W | SUPER_WEAPON | 1 | none yet | registry, rc, dbg |
| 23 | T | ATTACK_MOVE | 1 | OR-01 | registry, rc, st-k |
| 24 | Ctrl+D | DEPLOY | 2 | CBA-10 DEPLOY | registry, rc, ab10 |
| 25 | Ctrl+Z | SPREAD_OUT | 2 | CBA-10 SPREAD_OUT | registry, rc, ab10 |
| 26 | Ctrl+J | JET_PACK | 2 | CBA-10 JET_PACK | registry, rc, ab10 |
| 27 | K | THERMAL_DETONATOR | 2 | CBA-10 STICKY_BOMB | registry, rc, ab10 |
| 28 | Ctrl+K | THERMAL_DETONATOR_DROP | 2 | CBA-10 UNTARGETED_STICKY_BOMB | registry, rc, ab10 |
| 29 | Ctrl+G | ROCKET_ATTACK | 2 | CBA-10 ROCKET_ATTACK | registry, rc, ab10 |
| 30 | Ctrl+F | CABLE_ATTACK | 2 | CBA-10 CABLE_ATTACK | registry, rc, ab10 |
| 31 | Ctrl+O | SENSOR_PING | 2 | CBA-10 FOW_REVEAL_PING | registry, rc, ab10 |
| 32 | Ctrl+B | BOOST_WEAPON_POWER | 2 | CBA-10 POWER_TO_WEAPONS | registry, rc, ab10 |
| 33 | Ctrl+X | SELF_DESTRUCT | 2 | CBA-10 SELF_DESTRUCT | registry, rc, ab10 |
| 34 | Ctrl+H | DEPLOY_STORMTROOPERS | 2 | CBA-10 DEPLOY_TROOPERS | registry, rc, ab10 |
| 35 | Ctrl+M | MAXIMUM_FIREPOWER | 2 | CBA-10 MAXIMUM_FIREPOWER | registry, rc, ab10 |
| 36 | Ctrl+N | SPRINT | 2 | CBA-10 SPRINT | registry, rc, ab10 |
| 37 | Ctrl+C | SYSTEM_CONTROL | 2 | CBA-10 LURE | registry, rc, ab10, dbg |
| 38 | Ctrl+E | REMOTE_EXPLOSIVE | 2 | CBA-10 PLACE_REMOTE_BOMB | registry, rc, ab10 |
| 39 | Ctrl+R | DETONATE_REMOTE | 2 | CBA-10 DETONATE_REMOTE_BOMB | registry, rc, ab10 |
| 40 | Ctrl+U | MAGNEPULSE_SHOT | 2 | none yet | registry, rc, dbg |
| 41 | Ctrl+L | LASER_DEFENSE | 2 | CBA-10 LASER_DEFENSE | registry, rc, ab10 |
| 42 | Ctrl+S | STIM_PACK | 2 | CBA-10 STIM_PACK | registry, rc, ab10 |
| 43 | Ctrl+I | SWAP_WEAPONS | 2 | CBA-10 SWAP_WEAPONS | registry, rc, ab10 |
| 44 | Ctrl+T | MINOR_LIFE_DRAIN | 2 | CBA-10 DRAIN_LIFE | registry, rc, ab10 |
| 45 | Ctrl+P | PROXIMITY_MINES | 2 | CBA-10 PROXIMITY_MINES | registry, rc, ab10 |
| 46 | Shift+O | DEFEND | 3 | CBA-10 DEFEND | registry, rc, ab10 |
| 47 | Shift+T | TRACTOR_BEAM | 3 | CBA-10 TRACTOR_BEAM | registry, rc, ab10 |
| 48 | Shift+G | GRAVITY_WELL | 3 | CBA-10 INTERDICT | registry, rc, ab10 |
| 49 | Shift+B | BARRAGE_AREA | 3 | CBA-10 BARRAGE | registry, rc, ab10 |
| 50 | Shift+H | HUNT_ENEMIES | 3 | CBA-10 HUNT | registry, rc, ab10 |
| 51 | Shift+E | BOOST_ENGINE_POWER | 3 | CBA-10 TURBO | registry, rc, ab10 |
| 52 | Shift+L | LURE_FIGHTERS | 3 | CBA-10 LURE | registry, rc, ab10 |
| 53 | Shift+M | MISSILE_JAMMING_FIELD | 3 | CBA-10 MISSILE_SHIELD | registry, rc, ab10 |
| 54 | Shift+W | LOCK_WINGS | 3 | CBA-10 SPOILER_LOCK | registry, rc, ab10 |
| 55 | Shift+I | ION_CANON_SHOT | 3 | CBA-10 ION_CANNON_SHOT | registry, rc, ab10 |
| 56 | Shift+D | DESTROY_PLANET | 3 | none yet | registry, rc, dbg |
| 57 | Shift+J | SENSOR_JAMMING | 3 | CBA-10 SENSOR_JAMMING | registry, rc, ab10 |
| 58 | Shift+C | STEALTH | 3 | CBA-10 STEALTH | registry, rc, ab10 |
| 59 | Shift+N | LEECH_SHIELDS | 3 | CBA-10 LEECH_SHIELDS | registry, rc, ab10 |
| 60 | Shift+Z | BUZZ_DROIDS | 3 | CBA-10 BUZZ_DROIDS | registry, rc, ab10 |
| 61 | Shift+A | SUPER_LASER | 3 | CBA-10 SUPER_LASER | registry, rc, ab10 |
| 62 | Shift+K | CLUSTER_BOMB | 3 | CBA-10 CLUSTER_BOMB | registry, rc, ab10 |
| 63 | Shift+P | SPACE_LASER_DEFENSE | 3 | CBA-10 LASER_DEFENSE | registry, rc, ab10 |
| 64 | Shift+S | SPACE_SELF_DESTRUCT | 3 | CBA-10 SELF_DESTRUCT | registry, rc, ab10 |
| 65 | Shift+F | FULL_SALVO | 3 | CBA-10 FULL_SALVO | registry, rc, ab10 |
| 66 | Shift+Q | DEPLOY_SQUADRON | 3 | CBA-10 DEPLOY_SQUAD | registry, rc, ab10 |
| 67 | NumMinus | DROID_ADVISOR | 4 | none yet | registry, rc, dbg |
| 68 | Enter | INITIATE_CHAT | 4 | MPC-01 chat | registry, rc, dbg |
| 69 | Up | SCROLL_UP | 4 | ST-K3 camera | registry, rc, dbg |
| 70 | Down | SCROLL_DOWN | 4 | ST-K3 camera | registry, rc, dbg |
| 71 | Left | SCROLL_LEFT | 4 | ST-K3 camera | registry, rc, dbg |
| 72 | Right | SCROLL_RIGHT | 4 | ST-K3 camera | registry, rc, dbg |
| 73 | End | CAMERA_RESET | 4 | none yet | registry, rc, dbg |
| 74 | PageUp | CAMERA_CENTER | 4 | none yet | registry, rc, dbg |
| 75 | Home | CAMERA_HOME | 4 | WGUI-138 home planet | registry, rc, dbg |
| 76 | Insert | TACTICAL_OVERVIEW | 4 | tactical overview | registry, rc, st-k |
| 77 | ScrollLock | TETHER_CAMERA | 4 | tether camera | registry, rc, dbg |
| 78 | Space | BATTLE_CAM | 4 | battle camera | registry, rc, dbg |
| 79 | C | CINEMATIC_PREVIEW | 4 | BCAM-28 unit preview | registry, rc, dbg |
| 80 | F12 | SCREEN_SHOT | 4 | none yet | registry, rc, dbg |
| 81 | F6 | QUICK_SAVE | 4 | galactic quick save | registry, rc, dbg |
| 82 | F5 | QUICK_LOAD | 4 | galactic quick load | registry, rc, dbg |
| 83 | Tab | MISSION_HOLOCRON | 4 | WGP-212 holocron | registry, rc, dbg |
| 84 | Num1 | TAUNT_ONE | 4 | none yet | registry, rc, dbg |
| 85 | Num2 | TAUNT_TWO | 4 | none yet | registry, rc, dbg |
| 86 | Num3 | TAUNT_THREE | 4 | none yet | registry, rc, dbg |
| 87 | Shift+Y | GIVE_CREDITS | 4 | none yet | registry, rc, dbg |
| 88 | I | TOGGLE_INTERFACE | 4 | interface toggle | registry, rc, dbg |
| 89 | P | TOGGLE_PLAYER_LIST | 4 | player list | registry, rc, dbg |
| 90 | Alt+K | LUCKY_SHOT | 5 | CBA-10 LUCKY_SHOT | registry, rc, ab10 |
| 91 | Alt+W | CALL_WINGMEN | 5 | CBA-10 REPLENISH_WINGMEN | registry, rc, ab10 |
| 92 | Alt+H | FORCE_CRUSH | 5 | CBA-10 FORCE_TELEKINESIS | registry, rc, ab10 |
| 93 | Alt+P | FORCE_PUSH | 5 | CBA-10 FORCE_WHIRLWIND | registry, rc, ab10 |
| 94 | Alt+L | FORCE_LIGHTNING | 5 | CBA-10 FORCE_LIGHTNING | registry, rc, ab10 |
| 95 | Alt+O | FORCE_CORRUPT | 5 | CBA-10 AREA_EFFECT_CONVERT | registry, rc, ab10 |
| 96 | Alt+Z | FORCE_PROTECT | 5 | none yet | registry, rc, dbg |
| 97 | Alt+V | CAPTURE_VEHICLE | 5 | CBA-10 CAPTURE_VEHICLE | registry, rc, ab10 |
| 98 | Alt+Y | EJECT_VEHICLE_THIEF | 5 | CBA-10 EJECT_VEHICLE_THIEF | registry, rc, ab10 |
| 99 | Alt+X | PROTON_BEAM | 5 | CBA-10 ENERGY_WEAPON | registry, rc, ab10 |
| 100 | Alt+M | SEISMIC_CHARGE | 5 | CBA-10 HARMONIC_BOMB | registry, rc, ab10 |
| 101 | Alt+[ | WEAKEN | 5 | CBA-10 WEAKEN_ENEMY | registry, rc, ab10 |
| 102 | Alt+] | INVULNERABILITY | 5 | CBA-10 INVULNERABILITY | registry, rc, ab10 |
| 103 | Alt+/ | AOE_STUN | 5 | CBA-10 AREA_EFFECT_STUN | registry, rc, ab10 |
| 104 | Alt+, | COMMAND_TURRET | 5 | CBA-10 TARGETED_HACK | registry, rc, ab10 |
| 105 | Alt+. | REPAIR_VEHICLE | 5 | CBA-10 TARGETED_REPAIR | registry, rc, ab10 |
| 106 | Alt+J | FLAME_THROWER | 5 | CBA-10 FLAME_THROWER | registry, rc, ab10 |
| 107 | Alt+; | REDIRECT_FIREPOWER | 5 | CBA-10 CONCENTRATE_FIRE | registry, rc, ab10 |
| 108 | Alt+T | LIGHTSABER_THROW | 5 | CBA-10 SABER_THROW | registry, rc, ab10 |
| 109 | Alt+C | HERO_CLOAK | 5 | CBA-10 FORCE_CLOAK | registry, rc, ab10 |
| 110 | Alt+U | FORCE_CONFUSE | 5 | CBA-10 FORCE_CONFUSE | registry, rc, ab10 |
| 111 | Alt+S | FORCE_SIGHT | 5 | CBA-10 FORCE_SIGHT | registry, rc, ab10 |
| 112 | Alt+E | BERSERKER | 5 | CBA-10 BERSERKER | registry, rc, ab10 |
| 113 | Alt+- | CONTAMINATE | 5 | none yet | registry, rc, dbg |
| 114 | Alt+I | INFECTION | 5 | CBA-10 INFECTION | registry, rc, ab10 |
| 115 | Alt+D | DRAIN_LIFE | 5 | CBA-10 DRAIN_LIFE | registry, rc, ab10 |
| 116 | Alt+R | SUMMON_RANCOR | 5 | CBA-10 SUMMON | registry, rc, ab10 |
| 117 | Alt+G | BLAST | 5 | CBA-10 BLAST | registry, rc, ab10 |
| 118 | Alt+F | SHIELD_FLARE | 5 | CBA-10 SHIELD_FLARE | registry, rc, ab10 |
| 119 | Alt+N | SONIC_STUN | 5 | CBA-10 STUN | registry, rc, ab10 |
| 120 | Alt+B | BRIBE | 5 | CBA-10 TACTICAL_BRIBE | registry, rc, ab10 |
| 121 | Alt+A | ASSAULT | 5 | CBA-10 FULL_SALVO | registry, rc, ab10 |
| 122 | Alt+Q | SENSOR_JAM | 5 | CBA-10 SENSOR_JAMMING | registry, rc, ab10 |

Indices 123..152 (KM-T4): 123..132 Ctrl+1..9, Ctrl+0; 133..142 Shift+1..9, Shift+0; 143..152 Alt+1..9,
Alt+0. All read by G-1; evidence registry, g-1, dbg (GQ-9031-A, GQ-9031-B).

The table rows tagged dbg carry the retail behaviour in the JSON (`retail`, with `debug_query`). In short:
11 selects all own units of the type under the cursor on screen; 12 next unit (galactic: next planet); 19 toggles
retreat for all units; 20 calls reinforcements; 21 places a radar beacon; 22 arms the first charged special
weapon, else the land bombing run; 67 toggles the droid log (or closes another advisor dialog); 68 opens chat
(multiplayer); 69..72 scroll while held; 73 resets, 74 centres the tactical camera; 75 home planet (galactic) or
home camera view (tactical); 77 tethers the camera to the selection; 78 battle cinematic camera (toggled on
release, held shot while down); 79 cinematic unit preview; 80 screenshot; 81 quick save; 82 quick load; 83
objectives (tactical) or mission summary (galactic); 84..86 taunts; 87 gives credits to teammates (multiplayer);
88 hides or shows the command bar and radar; 89 shows the player list. Every one is a live retail command.

**Debug-build confirm (2026-12-01).** Queries run read-only on the analysed debug build through the rig's
headless Ghidra; the results stay outside the repository. GQ-9031-A: the default-map builder and the registry
load and save (all 153 defaults equal the stored ones, every default chord is unique, count 153). GQ-9031-B: the
in-game key handlers (what each command does). GQ-9031-C: the per-index editor-row name table (all 123 rows
equal the `IDC_EDIT_` gadget at that index, so KM-T2's order is retail's own). GQ-9031-D: the keyboard options
pages (Accept, Back, Esc, Restore, page switches, the draft). GQ-9031-E: the profile registry root.
GQ-9031-F (2026-12-10): the profile's initial option values, the names it reads and writes, and what the Game
page's Accept writes.

## 3. Bindings, rows and project keys

| Rule | Behaviour | Source |
|---|---|---|
| KM-B1 | The binding belongs to the command; a row only displays and edits it. If a mod's RC drops a row, the command keeps its binding (default or override) and loses only its editor row. A row whose gadget names a command the table does not know shows disabled, with a reason. Nothing is keyed on FoC's row list or on a row's position. | project (mods = retail fidelity) |
| KM-B2 | Store: `eawr-settings.cfg` `key.<COMMAND>=<chord>` lines (ST-K1), overrides only. A command without a line uses the table default, or the project default where the project changed it (ST-K3 WASD moves, SH-01). Stored chords are physical keys; labels follow the active layout. An unbound override (KM-I4 import of an absent keycode, a player clearing a row) is stored as `key.<COMMAND>=none`; the reader treats `none` as unbound and does not fall back to the default (a missing line means the default). | ST-K1; ST-K3; PW decision 2026-12-01 |
| KM-B3 | A row whose command has no consumer in this build stays disabled, with the reason as its tooltip. It can still hold an override (imported or kept), so a later consumer honours it without a new import; the row then shows that key, and "Not available" while it holds none. Until it has a consumer the row reserves no chord: another binding may use its chord (KM-T6). | project; PW decision |
| KM-B4 | Project keys are not retail commands: SH-01 (Select own units, Select own units on screen), the galactic build tray key, the console key and the ST-K3 camera preset. They keep their own pages, defaults and reset (`IDC_SELECTION_KEYS_DEFAULTS` and the preset combo). | SH-01; ST-K3 |
| KM-B5 | **Keys that were fixed before (legacy EAWR-9031):** REINFORCE presses the reinforcements button. CAMERA_HOME goes to the home planet in the galaxy (WGUI-138) and resets the view in a battle. BATTLE_CAM and CINEMATIC_PREVIEW start the battle camera and the unit preview; BATTLE_CAM also starts the galactic tour, unless it is Space while Space pauses the galaxy. QUICK_SAVE and QUICK_LOAD act in the campaign. PLACE_BEACON also arms the galaxy ping (legacy EAWR-9382) (project choice, `docs/behaviour/galactic-paths.md`). MISSION_HOLOCRON shows or hides a battle's objective list and opens the galaxy's mission summary; its default Tab is also the galactic build tray's, so those two may share a chord and the tray answers in the galaxy (KM-I6). The galaxy's view reset, which the original lacks, is Ctrl+Home. CAMERA_RESET and CAMERA_CENTER have no galactic function in the original and no battle consumer yet. | WGUI-138; GCT-02; PU-70; WGP-212; KM-I6 |
| KM-B6 | **Camera scroll rows (legacy EAWR-9031):** SCROLL_UP, SCROLL_DOWN, SCROLL_LEFT and SCROLL_RIGHT are ordinary rows that the space, land and galactic cameras read while the key is held. The Camera keys choice (ST-K3) fills them: a row the player has not set shows and scrolls on its arrow, or under WASD on its letter (the arrow keeps scrolling too). A row the player set scrolls on that chord only, and the arrow and letter it left scroll nothing and are free for another command; an unbound row scrolls on nothing. Changing the Camera keys choice drops the four rows' own keys, so the choice fills them again; Restore does the same without touching the choice (KM-M2). A chord shared with another command warns on both rows and the lower index answers (KM-S5). The WASD choice's letters are refused to other commands while their scroll row follows the choice. The choice's command moves (ST-K3) stay with the choice, not with the rows. | project; ST-K3; KM-S5; KM-I6 |

## 4. Accept, Back and Restore

| Rule | Behaviour | Source |
|---|---|---|
| KM-M1 | Edits go to a draft of the map. Accept (`IDC_APPLY`) commits the draft to the settings file and disables itself until the next change. | MNU-14 |
| KM-M2 | **Restore scope (PW decision 2026-12-01):** Restore (`IDC_RESTORE_DEFAULTS`, on all five pages) drops every retail-command override from the draft, on all pages, not just the visible one. It does not touch the project keys of KM-B4 (selection keys, build tray, console) nor the camera preset: those are project choices with their own reset, and the preset is not a binding. Nothing is saved until Accept. | MNU-14 (retail rebuilds the whole temporary map); project |
| KM-M3 | Back (`IDC_OK`) returns to the options hub without committing: uncommitted edits are dropped. Retail keeps one draft for all five pages (switching pages keeps it); Back and Esc leave without committing, and opening the keyboard pages from the hub rebuilds the draft from the committed map, so only Accept saves. Esc while a row is being edited puts that row back to its committed key instead of leaving. This replaces today's commit-on-Back for the keyboard pages. | MNU-10; MNU-14; debug build (GQ-9031-D) |
| KM-M4 | The handler matches `IDC_RESTORE_DEFAULTS` exactly (the RC spelling). | RC |
| KM-M5 | **Back today (PR 3 deviation, kept as it was):** Back (`IDC_OK`) saves the draft and leaves; Esc leaves without saving. This is not KM-M3: retail's Back drops the draft. It is kept until the owner or the PW coordinator settles it (a one-line change in the page's Back handler); Accept is the explicit save either way. | project; KM-M3 |
| KM-M6 | **Capturing a row (PR 3):** a row whose command has a consumer that reads the map (KM-B3) arms on a click, on Enter while it has the keyboard focus, or on the pad's A. The next chord is its binding: a modifier alone waits; Esc or the pad's B cancels and leaves the draft as it was; a click on another row arms that row, a click on anything else ends the capture and goes on to what it hit (Accept while a row waits applies without binding). A key the map has no name for and a chord with two modifiers are refused and the row stays armed. A chord a project key holds (KM-B4) or the camera preset pans on is refused and the capture ends, with the reason in the status line. A chord another command with a consumer holds is bound, and both rows show a warning (KM-I6, KM-S5). A pad button, the stick and a mouse button are never a chord of these rows (SH-01 keeps its own mouse chords): a captured chord is a keyboard key. | project; KM-I6; KM-S5 |

## 5. Import from the retail game

An "Import from game" button on keyboard page 1 (a project-added control). There is no automatic read on
first start: the player chooses it, the summary says what changed, and Cancel undoes it.

| Rule | Behaviour | Source |
|---|---|---|
| KM-I1 | **Source:** FoC only. `Profiles` value `CurrentProfile`, falling back to `Profile0`. Read-only (DWORD values, read access); never written. The EaW key is ignored. The import reads the one profile KM-S4 describes, so it offers no per-mod choice (retail has no per-mod profile). | project; KM-S1; KM-S4 |
| KM-I2 | **Index to command:** this page's table (the JSON). Values are never matched by position against our own row list, and nothing per mod is hard-coded. | KM-T1..KM-T5 |
| KM-I3 | **What is imported:** only entries whose (virtual key, modifier) differs from the table default at that index. They become `key.<COMMAND>` overrides in the page draft: the page shows them and Accept saves them. Untouched entries keep following our defaults, including project deviations such as the WASD preset. | project |
| KM-I4 | **Conversion:** virtual key to scan code through the player's current layout, then to a physical-key chord; modifier 0..3 to none/Shift/Ctrl/Alt. Any other modifier value or an unmappable virtual key skips that entry with a note; the count is read capped at 153 as retail does (KM-S5), so indices past 153 are never read. Within the stored count, an absent keycode value imports as unbound and an absent modifier as none, as retail reads them (KM-S5). | project; KM-S1; KM-S5 |
| KM-I5 | **Unused commands:** only table indices are read (KM-I4), so no entry is unknown. A command nothing reads yet (no consumer) is stored (KM-B3; tooltip "Imported; not used by this build yet.") and counted apart. An imported camera scroll key is used at once (KM-B6). | project |
| KM-I6 | **Conflicts:** an imported chord that a project key holds (KM-B4, camera preset keys, mouse reservations) is not imported; the project key keeps it and the row says so ("Ctrl+Q kept by Select own units"). Two retail commands that share a chord in one context are taken as retail had them, because retail allowed that state (its editor warns and lets the player keep the shared chord; in play the lower index fires, KM-S5); both rows show a warning, neither is refused. | project; KM-T6; KM-S5 |
| KM-I7 | **Result line** under the rows, for example "Imported 4 keys from Forces of Corruption. 1 kept by a game setting, 2 not used by this build yet. Accept keeps them." Cancel without Accept drops the import. Back with an import pending drops the whole draft too, like any uncommitted edit (KM-M3); without one, Back keeps today's behaviour (KM-M5). Restore takes the imported keys out again. | project; KM-M3 |
| KM-I8 | **States:** default (key found), hover/focus, disabled ("No Forces of Corruption key settings found on this PC.", or "Windows only." off Windows; the status line of the page repeats the reason), error ("The key settings could not be read; nothing changed.", e.g. a damaged count) with nothing changed. A capture or test run never reads the registry. | project; UI four-state rule |
| KM-I9 | **Other settings:** the same button imports the retail options this build keeps a setting for, from the same `Player` key, only where the stored value differs from the value the retail game gives a new profile, so project defaults (master volume, vsync) stay for a player who never changed them. Sound: `VolumeMaster`, `VolumeSFX`, `VolumeSpeech`, `VolumeMusic` (float bits, 0..1, initial 0.75), `Subtitles`. Video: `ScreenWidth`/`ScreenHeight` and `WindowWidth`/`WindowHeight` (initial 800 x 600), `Windowed`, `VsyncEnabled` (initial off), `Gamma` (1.0), `HardwareCursor` (on), `GraphicsDetail` (2), `HeatDistortion` (-1). Game: `TacticalGameSpeed`, `StrategicGameSpeed` (2), `ScrollSpeed` (float, 0..3 over ten stops, 1.0), `AbsoluteScroll` (on), `RMBScroll`, `BothButtonsRotate`, `AlternateMouseControl`, `TooltipDelayed`, `RedGreenFactionColors`, `AutoResolve` (off), `AbilitiesDefaultToAutofire` (on). The Game page writes `ScrollSpeed` and `AbsoluteScroll`; `ScrollSpeedModifier` and `ScrollAbsolute` are other values and are not read. Not imported: `ScreenAA` and `ParticleDetail` (our levels are not the retail ones), the other advanced detail values (no consumer, scale not read), the widescreen check (the layout follows the window), network values and the profile fields. The values join the same draft: Accept saves and applies them, Cancel drops them. A value that cannot be read, or a size no display has, is left as it is. | registry observation; debug build (GQ-9031-F) |

Settings never enter the simulation, a replay or a hash (UI-C2): the key map and the import are
presentation only.

## 6. Open points

- Closed 2026-12-01 by the debug-build confirm: the 63 rows once marked "confirm pending" (28 page-1 and page-4
  rows, the four ability gaps, index 37, the group names 123..152) all match; no row changed. KM-S4 holds
  (one profile for all mods). KM-M3 changed: retail's Back drops uncommitted edits (it does not commit).
- Disc and GOG installs are expected to use the same registry key (same executable); unverified.
- Proton/Linux has no registry; the import button is disabled there (KM-I8).
