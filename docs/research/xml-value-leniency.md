# XML value leniency: where we read a tag more strictly than the original (legacy EAWR-8608)

The original reads every authored tag value leniently (empty, `TBD`, trailing text, text in a number tag, huge
numbers, boolean typos). Several of our readers refuse such a value, drop a row or read it as absent. This note holds
the reader inventory, the original's rules and the fix plan. Evidence cells say "debug build" (clean room); the
corpus counts behind it come from `tools/inventory/value_leniency_scan.py`, which takes its layer folders on the
command line and writes counts only (no mod text).

The regression tests are `unit_tables_retail_float_boundary` (eight inputs plus a control through `Object::fixed`)
and `xml_value_leniency_corpus` (one synthetic value per pattern below; later readers append rows).

Patterns found in the corpus that a strict reader refuses or mis-reads (tag and shape only):

| Tag | Value shape |
|---|---|
| Fire_Cone_Height | number-then-text |
| Fire_Cone_Height | empty |
| Fire_Cone_Width | empty |
| Fire_Range_Distance | number-then-text |
| Fire_Max_Recharge_Seconds | number-then-text |
| Fire_Min_Recharge_Seconds | number-then-text |
| Fire_Max_Recharge_Seconds | empty |
| Fire_Min_Recharge_Seconds | empty |
| Fire_Pulse_Delay_Seconds | non-numeric-text |
| Fire_Pulse_Delay_Seconds | empty |
| Defense_Duration_In_Secs | out-of-Q24-range |
| Duration_In_Secs | out-of-Q24-range |
| Projectile_Damage | out-of-Q24-range |
| Turret_Rest_Angle | component-not-a-number |
| Turret_Rotation_Offset | component-not-a-number |
| Max_Squad_Size | number-then-text |
| Shield_Flash_Duration | non-numeric-text |
| Shield_Flash_Scale | component-not-a-number |
| Is_Pulsing | non-numeric-text |

## 1. Rules the original follows (clean-room: behaviour notes only)

From `docs/unit-data.md` "Value rules", `docs/behaviour/loader-strictness-galactic.md` (LSA-P1..P5), `loader-strictness-land.md` (LSL-P1/P2, LSL-01), `include/eawr/data/retail_values.hpp` (AU-80..83). Evidence cell everywhere: "debug build".

| Input | Original | Rule |
|---|---|---|
| empty value | no value: earlier/inherited/default value stays | AU-80, LSA-P5 |
| `TBD` (exact, case-sensitive) | same as empty | AU-81 |
| whitespace-only | same as empty: object values are trimmed before the empty/`TBD` check, so no tag parser sees them | ML-24 (debug build) |
| non-numeric text in a float tag | reads 0 | LSL-P1, AU-82 |
| number followed by text (`1.5f`, `37.5.0`, `1,5`) | leading number, rest ignored | AU-82, LSL-P1 |
| fraction in an integer tag | truncates toward zero | LSA-P1 |
| negative in an unsigned tag | wraps to a huge unsigned value | LSA-P2 (consumer meaning per tag needs a walk) |
| out-of-range / huge float | no range check (infinity stored) | LSL-P1 |
| bool | `1`, or first letter Y/T (any case) = true; anything else false; `Nos`, `np`, `Tes` are all valid | AU-82 |
| names (objects, enums, categories) | ASCII case-insensitive; unknown name = warning, skipped | ET-T table, ML-53 |
| list tags | whitespace and comma separated; extra separators produce no entry | tokens() rule in unit-data.md |
| unknown tag | warning only | LSA-P5 |

## 2. Reader table

Verified = I read the code in this pass (V); sampled = grep/partial read, behaviour per the older inventory (S). Cells: what we do with each input. `ph` = empty/whitespace/TBD. Class: a matches, b stricter than the original, c looser/different, d unknown.

| # | Reader (file:line) | ph | non-numeric / trailing text | out of range | case / unknown name | list punctuation | Consequence | Class | V/S |
|---|---|---|---|---|---|---|---|---|---|
| R1 | `retail::float_value / integer_value / leading_number / integer_constant / boolean / is_placeholder` (`src/data/retail_values.cpp:69-180`) | skip (nullopt) | text -> 0, prefix kept; note when inexact | saturates (float) / int32 saturates | bool: first letter Y/T or `1`; case-insens | n/a | the reference implementation | a | V |
| R2 | `Object::single` + `Object::fixed` -> `number()` (`unit_support.cpp:372-430`; callers: 168 sites, 113 tags, `unit_tables_profiles/decode/land/identity.cpp`) | optional tag: skipped silently; **required tag: "required tag is absent" row** | **refused**: trim + one trailing `f`, then `Fixed::from_decimal`; `1,5`, `abc`, `130.0.0`, hex, `inf` all fail -> unresolved row, value absent | **refused** at >= 2^39 (`from_decimal` overflow) | n/a | n/a | value absent, consumer uses 0/default; no start refusal | **b** | V |
| R3 | `Object::retail_float` (`unit_support.cpp:431`; 27 land tags) | skip | prefix, note | saturates | n/a | n/a | lenient, the target behaviour | a | V |
| R4 | `Object::integer / read_integer / Loader::count` (`unit_support.cpp:380`, `unit_tables_decode.cpp:131`) | skip | prefix, text 0, note | int32 saturates; negative kept (wraps for unsigned fields, note) | n/a | n/a | lenient (SKI-02 fixed by PR-C4) | a | V |
| R5 | direct `number(child_text/child.raw_text)` in nested blocks: laser defence `special.cpp:305-322`, `nested.cpp:36-50,180`, `bonuses.cpp:100-148`, hardpoint angles `profiles.cpp:112-124` (3-token rule) | **empty is not skipped**: `number("")` fails, `read_number` returns 0 when empty (special.cpp:306) but `Expiration_Seconds`/`Recharge_Seconds` (nested.cpp:43-50) file an unresolved row | refused (as R2); `- 0.0, 0.0, 0.0` splits into 4 tokens -> "expected three decimal angles" | refused at >= 2^39: **duration reads 0** | n/a | tokens() comma+space | ability value 0/absent, silent | **b** | V (sampled sites) |
| R6 | hardpoint `Health` (`profiles.cpp:41-48`) | skip | **leading number kept** (HD-06) | outside range -> 0, slot starts destroyed | n/a | n/a | lenient since HD-06 | a | V |
| R7 (fixed by P3: per-registry-type reads, placeholders keep the default; the text below is the pre-fix state) | GameConstants scalars (`unit_support.cpp:858-950`, `last_child` direct scan) | **not skipped**: empty -> `number("")` fails -> unresolved row | refused unless `canonical_boolean` (yes/true/1/no/false/0, any case) or an `integer_constants` tag (retail int prefix) | refused | canonical bool only: `Tes`, `Y` = refused | list constants: every entry must be a decimal | constant absent -> consumer default; **required constant absent** note | **b** | V |
| R8 | motion / durability constants (`unit_motion.cpp:141-166,431-441,631-640`, `unit_durability.cpp:118-130`, `sim/tactical/motion.cpp:302-374`, `durability.cpp:193-250`) | via R7 | via R7, then ranges: `> 0`, `<= 65536`, etc.: **whole table refused** | refused | n/a | n/a | space battle load refuses | **b** (SKI-26/28/32/33/64-73) | S |
| R9 | `galactic::Record` number/whole/boolean (`data/galactic/galactic_data.cpp:51-130`) | skip (placeholder-aware) | prefix, issue `trailing_text`; `bad_value` only when no number | saturates | bool retail rule | tokens(); `position` needs exactly 3 tokens, `faction_numbers` 2 tokens + whole number (fraction -> row skipped, `:124-127`) | lenient except structure/fraction rows | a, b for fraction pairs | V |
| R10 | `GalacticType` table (`units/galactic_types.cpp:125-390,540-640`) | skip (`retail::single/is_placeholder`) | `retail::float_value` / `integer_value` | saturates | retail bool | n/a | lenient | a | V |
| R11 | campaign setup lists (`campaign/live_setup.cpp:1264-1269` neutralize range, `:1377-1384` respawn lists, `corruption_setup.cpp:171-176`, `story_rewards_live.cpp:329`) | via tokens | strict `Fixed::from_decimal` per entry; wrong count = note/skip or refuse | refused | `identity()` lookup, unknown skipped with note | comma/space | per row: skip / default (LSA-27/28 b rows) | b | V (sampled) |
| R12 | scoring: `battle_scoring.cpp:139-146,214-242` | skip (is_placeholder) | **refused**: `scoring_decimal` strict; `Create_Team` canonical-only (empty also refused); `Max_Squad_Size` fraction refused | refused | canonical bool | n/a | **whole `BattleScoring` set fails** | **b** | V |
| R12a | `campaign_scoring.cpp:64-70` `authored_fixed`, `galactic_battle_dialog.cpp:71-79` | `value()` does not skip ph, but failure -> nullopt -> default 0 | strict decimal, nullopt -> default 0 (dialog fixed by **the viewer result-table fix**: `read_result_number`) | default 0 | n/a | n/a | no refusal | a (after the viewer result-table fix) | V |
| R13 | skirmish inputs (`skirmish/inputs.cpp:303-332` MP_Default_*, `:418-436` credits bounds, `:545-549` unit cap, `:561-566` corruption multipliers, `:584-590` beacon lifetime, `:620-626` garrison delay, `:665-684` fog; `start.cpp:60-90` number/boolean/colour; `inputs.cpp:314` full-string `from_chars` int) | **refused**: `read()` returns "" -> number/bool/int fails -> `invalid` | refused (strict decimal, canonical bool, full-string int) | refused / zero | canonical bool only; `retail_flag` lenient only for placeholders in Is_Decoration etc. (`:258-261`) | colour: exactly 3 numbers 0-255 (`start.cpp:82`) | **skirmish start refused** with the tag named | **b** | V |
| R14 | `EffectiveObject::value()` consumers (`data/xml_merge.cpp:193` returns the last occurrence **including placeholders**; `single()` at `:205` is the placeholder-aware twin): `hud_shell.cpp:1092-1115`, `reference_catalog.cpp:24,82`, `space_populate_arrivals.cpp:565-996`, `auto_resolve_live.cpp:453-470`, `tactical_return_live.cpp:135-140`, `battle_audio_prepare.cpp`, `scene/space_population.cpp:27-34` (90 call sites in 38 files) | **placeholder reaches the parser**: each site decides on its own (most use `leading_number`/`from_chars`+nullopt: ok; `tactical_return_live.cpp:135` `number()` -> returns failure) | mixed: `leading_number` (ok), `from_chars` full-string (text -> unset), strict `number` (refuse) | mixed | mixed | tokens by hand | per site; the tactical-return one **refuses the battle return** on text/empty | b/c (site dependent) | V (sampled 9 files) |
| R15 | `data::fixed_value(XmlNode)` (`data/xml.cpp:647`; `scene_build.cpp` x2, `ai_perception_content.cpp` x2, `ai_selection_content.cpp`, `campaign/setup.cpp`, `environment_scene.cpp`) | **not skipped** (`from_decimal("")` fails) | strict | refused | n/a | n/a | scene/AI content row refused | b | S |
| R16 | UI command bar (`data/ui/command_bar.cpp:195-260`) | empty: field left unset + log | numeric prefix, extra characters logged | int32/float prefix | flag: `true/false/yes/no/0/1` only, else "ignored" (`Tes` unset) | tokens via whitespace | lenient except bool typo | a, c for bool | V |
| R17 | presentation/viewer constant parsers: camera (`presentation/camera/camera.cpp:46`, `constants_source.cpp:159-163,234`), sfx (`audio/sfx.cpp:30-69,127-132,430-460,986`), fog (`space/fog_field.cpp:36-115`), debris, credits (`ui/credits.cpp:33-125`), minimap (`ui/minimap.cpp:41-80`), hud_shell, world_ui, build_tray_files, income_breakdown (`:96` "not a boolean" fail), `map_mode_hud.cpp:1920` (strtod prefix) | field-specific (mostly: default kept) | full-string finite decimal / `from_chars` prefix: text -> default kept or **whole style/set refused** (camera set, credits style) | clamps / refuses | exact-case `Yes` at `minimap_view.cpp:81,94`, `unit_support.cpp:480` | n/a | presentation falls back to defaults; camera/credits may refuse the set | b/c | S (SKI-46..63, 50-62 re-grepped, not re-walked) |
| R18 | name lookups: `iequals` / `ascii_lower` maps (Catalog, factions, categories `profiles.cpp:155-165` ML-53) | n/a | n/a | n/a | case-insensitive; unknown category: reported, no bit | tokens() drops empty entries (so trailing `,` is fine) | skip + note | a (retail unknown-name behaviour unverified) | V |
| R19 | AI data / equations / Lua host tables (`script/foc/ai_data.cpp`, `ai_equations.cpp:314`, `script/pglua.cpp:132-193`, `script/numeric/q24_boundary.cpp:20`, `sim/galactic/story_engine.cpp:110-125`) | per LSA-46..49 | `GoalSetExtensionSize` strict integer, `Tactical_Budget_Allowance` non-numeric -> load fail, `AITerrainEffectiveness` cells strict | Q24 boundary refuse | n/a | n/a | AI table load fails | b | S (LSA rows; Lua values are not XML, not in the corpus) |

Reading the table: R2/R5/R7/R13/R12/R14/R15 are the strict group. Everything else matches or is a cosmetic difference.

## 5. Original behaviour per strict spot, and the ONE retail test where unknown

| Spot | Original behaviour | Source | Retail test if unknown (not run) |
|---|---|---|---|
| R2/R5 text, trailing text (`130.0.0`, `37.5.0`, `3000.0.0`) | leading number kept | AU-82, LSL-P1 (debug build, LSA-P3 parser walk) | none: known |
| R2/R5 `O.5`, `False` in a float tag | 0 | LSL-P1 | none |
| huge float (`1e15`) | stored as an IEEE float; the consumer's own conversion decides. `Defense_Duration_In_Secs`: x 30 into a signed 32-bit integer gives the smallest value, which wraps on the first service, so the shield stays up (WLD-02a) | LSL-P1 (parse); WLD-02a (debug build) for the laser defence; other consumers not read | none for the laser defence |
| required tag present but empty (`Fire_Cone_*`, `Fire_Max_Recharge_Seconds`) | AU-80: earlier/default value stays; **default value unknown** | AU-80; defaults not in docs | one test object: hardpoint with empty `Fire_Cone_Width/Height` and a target 60 degrees off axis; fires or not (reveals default 0 vs wide) |
| `Create_Team = Tes`, MP_Default bool typo | first letter Y/T (AU-82) | AU-82 | none |
| `- 0.0, 0.0, 0.0` vector | per-entry float parse; `-` alone = 0 | LSL-P1 for a float; **vector tokenizer unverified** | one test object with `Turret_Rest_Angle` `- 10.0, 0, 0` vs `-10.0, 0, 0`; compare rest pose in the model viewer |
| whitespace-only value | same as empty (values are trimmed first) | ML-24 (debug build); no retail run needed |
| `Is_Pulsing = Yes` | tag table says float | ET-T104 | LURE test object with `Is_Pulsing` Yes / 1 / 0; count pulses |
| `Build_Time_Seconds = 12.5` (integer tag, fraction) | atoi truncates | LSA-P1 | none |
| Shield_Flash_* = False | 0 (float) | LSL-P1 | none (presentation only; one screenshot if wanted) |

The whitespace-only test is the one worth running first: it decides whether the 1-4 whitespace-only values per layer matter at all, and it settles an open assumption in three docs.

## 6. Fix plan (fixes by reader, registry/data rules, no per-mod exceptions)

Rule for every item: the reader takes its type from the registry `value_type` (or the call site's fixed type), reads through `retail::` helpers, keeps the *structure* checks (a pair needs two tokens), and files a class-B/C load note instead of a refusal. One boundary unit test per reader, built from the same 8 inputs (empty, whitespace, `TBD`, text, trailing text, huge, negative, case/typo) and its accessor; one shared corpus regression test.

| # | Reader group | Change | Test | Size | Order |
|---|---|---|---|---|---|
| P1 (done) | R2 `Object::fixed` / `number()` | route through `retail::float_value` (exact flag -> note; saturate instead of overflow); keep "required + placeholder" = default-keeps (absent) but **not** an unresolved row; fix `unit_identity` digest only if rows are hashed (check `tables.unresolved` use in identity before the change; pins may move for mods only, not stock) | `unit_tables_retail_float_boundary`: all 8 inputs through `fixed()` via a tiny object catalog; stock identity unchanged | M | 1 |
| P2 (done for the values; the admission checks of land upgrade and redirect handlers and `Land_Damage_Thresholds` are still strict) | R5 direct `number()` in nested ability/hardpoint tables (laser defence, lure, bonuses, angles, `inaccuracy`) | one `Loader::real(tag_node)` helper over R1; angles tokenise with the retail per-entry rule (after the registry/retail test) | one test per table family (laser defence incl. 1e15, angle `- 0.0`) | M | 2 |
| P3 (done) | R7 GameConstants + R8 constants | skip placeholders (use `single`-like accessor), type per registry (`float`/`signed integer`/bool via `retail::boolean`), canonical bool only to *guess* untyped constants; second-line range validators (SKI-26..33, 64-73) degrade with notes instead of refusing the table (land of SK) | constants table test: 8 inputs per constant type; `Shield_Flash_Scale = False` | M | 3 |
| P4 | R12 scoring hosts (`battle_scoring.cpp`) + R14 (`EffectiveObject::value` consumers) | scoring: `retail::` readers (follow-up to the viewer result-table fix, **not** its dialog change); R14: add `EffectiveObject::real_value()` (placeholder -> inherited real, i.e. the `single()` logic) and switch parse sites to it; add a `main_guards`-style grep guard that flags a new `.value("Tag")` feeding a parser | `battle_scoring` tests for `Create_Team` empty/`Tes`, `Max_Squad_Size` `1s`, `Build_Cost_Credits` text; `tactical_return` countdown empty | S+M | 4 |
| P5 | R13 skirmish inputs/start | MP_Default_*, credits bounds, fog/beacon/garrison readers use R1; structural errors (missing tag, no 3-colour tuple) stay refusals | `skirmish_inputs_retail_values` per tag | M | 5 |
| P6 | R11 campaign-setup lists + R19 AI/data (LSA-20..29, 46..49 `b` rows) | per the LSA table | LSA tests already named "pending" | M each | after P1-P5 |
| P7 | bool unification (R16, minimap/audio/scene/UI, `Create_Team`) | one `retail::boolean` for XML bools; keep exact-case readers out | extend `retail_values` tests with `Tes`/`Np`/`>Yes` | S | with P3 |
| P8 | integer-tag fractions (looser side, c): `Build_Time_Seconds`, `Tactical_Build_Time_Seconds`, `Space_Retreat_Unit_Increment_Wait_Frames` | truncate where the registry type is integer | production table tests | S | after P1 |
| C1 | one **corpus regression test** | commit a trimmed fixture (one value of each pattern in section 3.1, synthetic, no mod text) and a registry-driven test that every `value_type` reader in P1-P5 accepts the 8 inputs without refusal; plus `tools/inventory/value_leniency_scan.py` (the cleaned scanner) in the nightly offline refresh, output published to `docs/tag-coverage/report` | `xml_value_leniency_corpus` | S | with P1 |

P8 status: `Tactical_Build_Time_Seconds` truncates (`Object::whole`). The galactic `Build_Time_Seconds` and `Build_Cost_Credits` already read the integer parse (LSA-15/16, tested in `galactic_types_tests`), and the viewer's `Space_Retreat_Unit_Increment_Wait_Frames` truncates through its integer cast. `Tactical_Build_Cost_Campaign`, `Tactical_Build_Cost_Multiplayer` and `Score_Cost_Credits` are signed integers in the engine table too, but no behaviour note says the original truncates them and stock authors fractions there (37.5), so they stay decimals until a source settles it (open). A negative `Tactical_Build_Time_Seconds` keeps its sign (the original wraps an unsigned tag; DEV-49), and the land company path (`load_land_company_production`) reads it the same way as the space production row (`land_company_build_time_fraction`).
