find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)

add_executable(land_contact_tests land_contact_tests.cpp)
target_link_libraries(land_contact_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(land_contact_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_contact_tests)
add_test(NAME land_contact_contracts COMMAND land_contact_tests)

add_executable(land_pad_occupy_tests land_pad_occupy_tests.cpp)
target_link_libraries(land_pad_occupy_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(land_pad_occupy_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_pad_occupy_tests)
add_test(NAME land_pad_occupy_contracts COMMAND land_pad_occupy_tests)

add_executable(land_movement_tests land_movement_tests.cpp)
target_link_libraries(land_movement_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(land_movement_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_movement_tests)
add_test(NAME land_movement_contracts COMMAND land_movement_tests)

add_executable(land_overlay_tests land_overlay_tests.cpp)
target_link_libraries(land_overlay_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(land_overlay_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_overlay_tests)
add_test(NAME land_overlay_contracts COMMAND land_overlay_tests)

add_executable(collision_overlay_tests collision_overlay_tests.cpp)
target_link_libraries(collision_overlay_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(collision_overlay_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(collision_overlay_tests)
add_test(NAME collision_overlay_contracts COMMAND collision_overlay_tests)

add_executable(land_generic_team_tests land_generic_team_tests.cpp)
target_link_libraries(land_generic_team_tests PRIVATE eawr::checkpoint eawr::skirmish eawr::platform)
target_compile_features(land_generic_team_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_generic_team_tests)
add_test(NAME land_generic_team_contracts COMMAND land_generic_team_tests)
set_tests_properties(land_generic_team_contracts PROPERTIES TIMEOUT 900)

add_executable(land_terrain_tests land_terrain_tests.cpp)
target_link_libraries(land_terrain_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(land_terrain_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_terrain_tests)
add_test(NAME land_terrain_contracts COMMAND land_terrain_tests)
eawr_add_game_data_test(NAME land_terrain_stock_maps COMMAND land_terrain_tests --installed)
set_tests_properties(land_terrain_stock_maps PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 1800)

add_executable(land_path_tests land_path_tests.cpp)
target_link_libraries(land_path_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(land_path_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_path_tests)
add_test(NAME land_path_contracts COMMAND land_path_tests)
eawr_add_game_data_test(NAME land_path_stock_maps COMMAND land_path_tests --installed)
set_tests_properties(land_path_stock_maps PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 1800)

add_executable(land_placement_tests land_placement_tests.cpp)
target_link_libraries(land_placement_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(land_placement_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_placement_tests)
add_test(NAME land_placement_contracts COMMAND land_placement_tests)

add_executable(upgrade_identity_tests upgrade_identity_tests.cpp)
target_link_libraries(upgrade_identity_tests PRIVATE eawr::skirmish)
target_compile_features(upgrade_identity_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(upgrade_identity_tests)
add_test(NAME upgrade_identity_contracts COMMAND upgrade_identity_tests)
add_test(NAME upgrade_identity_stock_contracts COMMAND upgrade_identity_tests --stock)
set_tests_properties(upgrade_identity_stock_contracts PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")

# #4006: faction names of a replay's players come from the loaded data (no game data).
add_executable(faction_names_tests faction_names_tests.cpp)
target_link_libraries(faction_names_tests PRIVATE eawr::battle eawr::data)
target_compile_features(faction_names_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(faction_names_tests)
add_test(NAME skirmish_faction_names COMMAND faction_names_tests)

# PL-11/FH-13: the AI treats only craft a squadron lists as squadron members (no game data).
add_executable(ai_squadron_member_tests ai_squadron_member_tests.cpp)
target_link_libraries(ai_squadron_member_tests PRIVATE eawr::skirmish)
target_compile_features(ai_squadron_member_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ai_squadron_member_tests)
add_test(NAME skirmish_ai_squadron_member COMMAND ai_squadron_member_tests)

# MAT-01 to MAT-10: the demo attract's settings, cycle, clocks, keys and saved camera (no game data).
add_executable(attract_tests attract_tests.cpp)
target_link_libraries(attract_tests PRIVATE eawr::skirmish)
target_compile_features(attract_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(attract_tests)
add_test(NAME skirmish_attract_contracts COMMAND attract_tests)

# ML-31/ML-38: the battle scoring manifest pins every module of the directories its scheduler searches (no game data).
add_executable(battle_scoring_admission_tests battle_scoring_admission_tests.cpp)
target_link_libraries(battle_scoring_admission_tests PRIVATE eawr::platform_live_ai eawr::platform eawr::campaign eawr::units eawr::data eawr::vfs)
target_include_directories(battle_scoring_admission_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/script/foc)
target_compile_features(battle_scoring_admission_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(battle_scoring_admission_tests)
add_test(NAME skirmish_battle_scoring_admission COMMAND battle_scoring_admission_tests)
# An installed mod's own scoring script answers every results control (its results functions call GameRandom, L-54).
eawr_add_game_data_test(NAME skirmish_battle_scoring_mod_results
    COMMAND battle_scoring_admission_tests --installed-mod 1397421866)
set_tests_properties(skirmish_battle_scoring_mod_results PROPERTIES LABELS "game-data;mod-data" TIMEOUT 900)

# MAT-15, MAT-16: the stock demo map's battle keeps going on the installed game (needs EAWR_EAW_GAME_ROOT).
add_executable(attract_lively_tests attract_lively_tests.cpp)
target_link_libraries(attract_lively_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(attract_lively_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(attract_lively_tests)
add_test(NAME skirmish_attract_lively COMMAND attract_lively_tests 9000 1 2 4 8)
set_tests_properties(skirmish_attract_lively PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 3600)
add_test(NAME skirmish_attract_cycle COMMAND attract_lively_tests 36000 8)
set_tests_properties(skirmish_attract_cycle PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 3600
    LABELS "long;batch-only")

set(EAWR_SKIRMISH_FIXTURES "${CMAKE_CURRENT_LIST_DIR}/fixtures")

add_executable(skirmish_start_tests skirmish_start_tests.cpp
    minimap_default_evidence.cpp
    skirmish_start_synthetic_tests.cpp
    skirmish_start_placement_tests.cpp
    skirmish_setup_contract_tests.cpp
    skirmish_start_placed_tests.cpp
    skirmish_start_foc_tests.cpp
    skirmish_start_pad_tests.cpp)
target_link_libraries(skirmish_start_tests PRIVATE eawr::skirmish eawr::platform eawr::ui_model)
target_compile_features(skirmish_start_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(skirmish_start_tests)
add_test(NAME skirmish_start_contracts COMMAND skirmish_start_tests "${EAWR_SKIRMISH_FIXTURES}")
eawr_add_game_data_test(NAME skirmish_start_installed_contracts
    COMMAND skirmish_start_tests "${EAWR_SKIRMISH_FIXTURES}" --installed)
add_test(
    NAME sim_headless_skirmish_contract
    COMMAND
        "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_skirmish_cli.py"
        --program "$<TARGET_FILE:sim_headless>"
        --fixtures "${EAWR_SKIRMISH_FIXTURES}"
)
eawr_add_game_data_test(NAME sim_headless_skirmish_installed_contract
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_skirmish_cli.py"
        --program "$<TARGET_FILE:sim_headless>"
        --fixtures "${EAWR_SKIRMISH_FIXTURES}" --installed)

# The FoC tactical AI battle (#79): needs EAWR_EAW_GAME_ROOT, skipped otherwise.
add_executable(foc_ai_tests foc_ai_tests.cpp
    foc_ai_content_tests.cpp
    foc_ai_runner_tests.cpp
    foc_ai_probe_tests.cpp
    foc_ai_profile_tests.cpp)
target_link_libraries(foc_ai_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(foc_ai_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(foc_ai_tests)
add_test(NAME foc_ai_battle COMMAND foc_ai_tests)
eawr_add_game_data_test(NAME foc_capital_avoidance COMMAND foc_ai_tests --capital-avoidance)
set_tests_properties(foc_capital_avoidance PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 1800)
# GFS-A24 release acceptance runs BOTH the pure identity profile and the restore row below.
eawr_add_game_data_test(NAME foc_ai_player_stream_profile COMMAND foc_ai_tests --player-stream-profile 5400)
set_tests_properties(foc_ai_player_stream_profile PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:"
    LABELS "game-data;opt-in;batch-only" TIMEOUT 3600 RUN_SERIAL TRUE)
eawr_add_game_data_test(NAME foc_ai_player_stream_reference COMMAND foc_ai_tests --player-stream-profile 5400 1)
set_tests_properties(foc_ai_player_stream_reference PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:"
    LABELS "game-data;opt-in;batch-only" TIMEOUT 1800 RUN_SERIAL TRUE)
eawr_add_game_data_test(NAME foc_ai_player_stream_restore COMMAND foc_ai_tests --player-stream-restore 5400)
set_tests_properties(foc_ai_player_stream_restore PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:"
    LABELS "game-data;opt-in;batch-only" TIMEOUT 1800 RUN_SERIAL TRUE)
eawr_add_game_data_test(NAME foc_ai_serial_profile COMMAND foc_ai_tests --serial-profile 5400)
set_tests_properties(foc_ai_serial_profile PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:"
    LABELS "game-data;performance;opt-in;batch-only" TIMEOUT 3600)
eawr_add_game_data_test(NAME foc_ai_serial_breakdown COMMAND foc_ai_tests --serial-profile 5400 1 6)
set_tests_properties(foc_ai_serial_breakdown PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:"
    LABELS "game-data;performance;opt-in;batch-only" TIMEOUT 1800)
add_test(NAME foc_ai_squadron_idle_trace COMMAND foc_ai_tests --squadron-idle-trace 3600)
set_tests_properties(foc_ai_squadron_idle_trace PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 2520)
# Wall budget rounds 1.5 * 1660.26s measured whole-case time up to minutes.
set_tests_properties(foc_ai_battle PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 2520 RUN_SERIAL TRUE)
add_test(NAME foc_ai_stock_economy_witness COMMAND foc_ai_tests --stock-economy-witness)
# Wall budget rounds 1.5 * 1027.5s measured whole-case time up to minutes.
set_tests_properties(foc_ai_stock_economy_witness PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:"
    LABELS "long;stock-economy" TIMEOUT 1560)
# WAB-70..76: the Underworld AI fires BUZZ_DROIDS from its StarVipers through the Lua calls (needs EAWR_EAW_GAME_ROOT).
add_test(NAME foc_ai_underworld_buzz COMMAND foc_ai_tests --underworld 3600)
set_tests_properties(foc_ai_underworld_buzz PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# EX-46: under the stock Underworld plans alone, the plans' Target_In_Range handler activates BUZZ_DROIDS (needs EAWR_EAW_GAME_ROOT).
add_test(NAME foc_ai_underworld_target_in_range COMMAND foc_ai_tests --underworld-stock 9000)
set_tests_properties(foc_ai_underworld_target_in_range PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# WAB-80..83: the Underworld AI switches FULL_SALVO on for its Interceptor IV frigates through the Lua calls (needs EAWR_EAW_GAME_ROOT).
add_test(NAME foc_ai_underworld_salvo COMMAND foc_ai_tests --interceptor 3600)
set_tests_properties(foc_ai_underworld_salvo PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# WSD-01..09: the Underworld AI's Vengeance frigates self-destruct through the Lua calls (needs EAWR_EAW_GAME_ROOT).
add_test(NAME foc_ai_underworld_selfdestruct COMMAND foc_ai_tests --vengeance 5400)
set_tests_properties(foc_ai_underworld_selfdestruct PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# WST-16: the Underworld AI against a cloaking Vengeance stays stealth-blind and moves on (needs EAWR_EAW_GAME_ROOT).
add_test(NAME foc_ai_cloaked_enemy COMMAND foc_ai_tests --cloaked 2400)
set_tests_properties(foc_ai_cloaked_enemy PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
add_test(NAME foc_ai_underworld_leech COMMAND foc_ai_tests --keldabe 1800)
set_tests_properties(foc_ai_underworld_leech PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# WLU-10: the Underworld AI's A-wings switch LURE on through the Lua calls (needs EAWR_EAW_GAME_ROOT).
add_test(NAME foc_ai_underworld_lure COMMAND foc_ai_tests --awing 3600)
set_tests_properties(foc_ai_underworld_lure PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# WHE-33/67: IG-2000's native object script casts in an installed-data battle on 1/2/4/8 workers.
add_test(NAME foc_ai_underworld_corrupt COMMAND foc_ai_tests --ig2000 450)
set_tests_properties(foc_ai_underworld_corrupt PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# WAB-36: under the stock plans the AI Keldabe autofires LEECH_SHIELDS onto its attack target.
add_test(NAME foc_ai_underworld_leech_autofire COMMAND foc_ai_tests --keldabe-autofire 1800)
set_tests_properties(foc_ai_underworld_leech_autofire PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# WAB-36: under the stock plans the AI Star Destroyer autofires TRACTOR_BEAM onto its attack target.
add_test(NAME foc_ai_tractor_autofire COMMAND foc_ai_tests --tractor 1800)
set_tests_properties(foc_ai_tractor_autofire PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# WAB-36, WHE-24: under the stock plans the AI Home One autofires CONCENTRATE_FIRE; its escorts fire on the target.
add_test(NAME foc_ai_concentrate_autofire COMMAND foc_ai_tests --concentrate 1800)
set_tests_properties(foc_ai_concentrate_autofire PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")

# The FoC goal system and space plans in the M2 battle (#449): needs EAWR_EAW_GAME_ROOT.
add_executable(foc_plan_tests foc_plan_tests.cpp
    foc_plan_cases.cpp)
target_link_libraries(foc_plan_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(foc_plan_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(foc_plan_tests)
# WGS-66: installed stock Engine/Freestore continuation; supplied content is validated.
eawr_add_game_data_test(NAME foc_tactical_native_continuation COMMAND foc_plan_tests --native-continuation)
set_tests_properties(foc_tactical_native_continuation PROPERTIES TIMEOUT 600 ENVIRONMENT "EAWR_VERIFY_GALACTIC_HASH=1")
set_property(TEST foc_tactical_native_continuation APPEND PROPERTY LABELS game-data)
add_test(NAME foc_plan_battle COMMAND foc_plan_tests)
# Wall budget rounds 1.5 * 3210.46s measured whole-case time up to minutes.
set_tests_properties(foc_plan_battle PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 4860)
# PL-01/02/03: seed 3 is an explicit long-tail counterexample to the per-PR
# 18000-tick cohort: first start 29837, first order 29854 in a 36000-tick probe.
# Keep a 600-tick project margin; wall budget rounds 1.5 * 486.267s up to minutes.
add_test(NAME foc_plan_long_tail COMMAND foc_plan_tests --attack-long-tail 30437)
set_tests_properties(foc_plan_long_tail PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:"
    LABELS "long;batch-only" TIMEOUT 780)
add_test(NAME foc_ai_economy_2 COMMAND foc_plan_tests 12000 "" "" --economy 2)
set_tests_properties(foc_ai_economy_2 PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
add_test(NAME foc_ai_economy_4 COMMAND foc_plan_tests 12000 "" "" --economy 4)
set_tests_properties(foc_ai_economy_4 PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
add_test(NAME foc_ai_economy_8 COMMAND foc_plan_tests 12000 "" "" --economy 8)
set_tests_properties(foc_ai_economy_8 PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
add_test(NAME foc_ai_reinforce_position COMMAND foc_plan_tests 3600
    "${CMAKE_CURRENT_BINARY_DIR}/reinforce-position.eawr-replay" "" --reinforce-regression)
set_tests_properties(foc_ai_reinforce_position PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
add_test(NAME foc_ai_underworld COMMAND foc_plan_tests 12000 "" "" --underworld)
set_tests_properties(foc_ai_underworld PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
foreach(faction Rebel Empire Underworld)
    add_test(NAME foc_ai_special_weapon_${faction} COMMAND foc_plan_tests --special-weapons ${faction} 18000)
    set_tests_properties(foc_ai_special_weapon_${faction} PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
endforeach()

# Skirmish battle saves (docs/checkpoint-format.md "Skirmish battle saves"): the tactical-host codec, and
# with installed game data a stock 3v3 AI battle saved at three ticks, loaded and continued on 1 and 8 workers
# with every hash equal to the uninterrupted run. Optional: --mod-root <chain> --map <path> for a mod scene.
add_executable(skirmish_save_tests save_tests.cpp)
target_link_libraries(skirmish_save_tests PRIVATE eawr::checkpoint eawr::skirmish eawr::platform eawr::platform_live_ai)
target_compile_features(skirmish_save_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(skirmish_save_tests)
# The viewer's header-only skirmish save hints (#3989), checked with the save file they go into.
target_include_directories(skirmish_save_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
add_test(NAME skirmish_save_contracts COMMAND skirmish_save_tests
    --cursor-fixture "${PROJECT_SOURCE_DIR}/tests/replay/fixtures/tactical-v2.eawr-replay")
eawr_add_game_data_test(NAME skirmish_save_continue_installed COMMAND skirmish_save_tests --installed 2400)
# The committed small space save (tests/skirmish/fixtures/saves/): equal to a fresh save, loads, continues on 1 and 8
# workers. After a format change: skirmish_save_tests --save-fixture <replay> <save> --write, or
# tools/replay/skirmish_save_fixture.py --log <this test's verbose log> on a pool build.
add_test(NAME skirmish_save_fixture COMMAND skirmish_save_tests --save-fixture
    "${PROJECT_SOURCE_DIR}/tests/replay/fixtures/tactical-v2.eawr-replay"
    "${PROJECT_SOURCE_DIR}/tests/skirmish/fixtures/saves/tactical-v2-host.eawr-ckp")
add_test(NAME python_skirmish_save_fixture_tool
    COMMAND "${Python3_EXECUTABLE}" -m pytest -q "${CMAKE_CURRENT_SOURCE_DIR}/test_save_fixture_tool.py"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
set_tests_properties(skirmish_save_continue_installed PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 3600)

# The Empire AI's burn attack on the starbase after the Rebel fleet is gone (#532): needs EAWR_EAW_GAME_ROOT.
add_executable(foc_burn_tests foc_burn_tests.cpp)
target_link_libraries(foc_burn_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(foc_burn_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(foc_burn_tests)
add_test(NAME foc_burn_battle COMMAND foc_burn_tests)
set_tests_properties(foc_burn_battle PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")

# The owner's path benchmark (#520): the 20-ship order's searches pinned by their work and the
# per-tick search budget held (space-movement PC-07); prints the tick times. Needs
# EAWR_EAW_GAME_ROOT, skipped otherwise.
add_test(NAME path_bench_owner_work
    COMMAND path_bench --selection owner --workers 1,4 --timing off
        --pin "${EAWR_SKIRMISH_FIXTURES}/path-bench-owner.work.csv")
set_tests_properties(path_bench_owner_work PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")

# The land path benchmark (docs/behaviour/land-pathfinding.md): one stock land map's searches, planned
# whole and run through the throttled slice scheduler at 1 and 4 workers, must give the same routes.
# Needs EAWR_EAW_GAME_ROOT, skipped otherwise.
add_test(NAME path_bench_land COMMAND path_bench --land --searches 40 --workers 1,4 --timing off)
set_tests_properties(path_bench_land PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")

# The close-range battle benchmark (#601) at size S, trimmed to its first 600 ticks (the fighters
# engage, the hangars launch and the deaths start): every tick's state hash must agree across 1, 2, 4
# and 8 workers. Needs EAWR_EAW_GAME_ROOT, skipped otherwise.
add_test(NAME path_bench_melee_workers
    COMMAND path_bench --melee s --ticks 600 --workers 1,2,4,8 --timing off)
set_tests_properties(path_bench_melee_workers PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")

# The soak's invariants and command line (#627), tested without the game.
add_executable(ai_progression_probe ai_progression_probe.cpp)
target_link_libraries(ai_progression_probe PRIVATE eawr::skirmish eawr::platform)
target_compile_features(ai_progression_probe PRIVATE cxx_std_20)
eawr_target_project_warnings(ai_progression_probe)
eawr_add_game_data_test(NAME foc_ai_station_pace
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/station_pace_check.py"
        "$<TARGET_FILE:ai_progression_probe>" "${CMAKE_CURRENT_BINARY_DIR}/station-pace")
set_tests_properties(foc_ai_station_pace PROPERTIES
    SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data" TIMEOUT 1800)
# #10503: the stock AIs must reach tech 2 and buy units from their level-2 starbase (ten game minutes).
eawr_add_game_data_test(NAME foc_ai_tier2_buys
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tier2_buys_check.py"
        "$<TARGET_FILE:ai_progression_probe>" "${CMAKE_CURRENT_BINARY_DIR}/tier2-buys")
set_tests_properties(foc_ai_tier2_buys PROPERTIES
    SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data;ai-tier2" TIMEOUT 1800)
# Coordinator-defined #3716 acceptance remains outside CTest/default release
# suites while the timing gap is open. This target is deliberately not ALL.
add_custom_target(foc_ai_extractor_lifetime
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CMAKE_CURRENT_LIST_DIR}/extractor_lifetime_check.py"
        "${CMAKE_CURRENT_BINARY_DIR}/extractor_lifetime_check.py"
    DEPENDS ai_progression_probe
    COMMENT "Prepare the manual #3716 acceptance runner (execute separately with an installed root)"
    VERBATIM)
# #1933: 60000-tick AI-vs-AI duels on the live skirmish economy with the full stock menu, logging
# superweapon purchase, permission, readiness and population room. Observation only; outputs under
# the build tree's superweapon-long/ folder.
foreach(duel Rebel:Empire Underworld:Empire Underworld:Rebel)
    string(REPLACE ":" "_" duel_name "${duel}")
    add_test(NAME foc_ai_superweapon_long_${duel_name}
        COMMAND ai_progression_probe env data/art/maps/_mp_space_coruscant.ted Normal_Default 60000 1
            "${CMAKE_CURRENT_BINARY_DIR}/superweapon-long/${duel_name}" duel:${duel})
    set_tests_properties(foc_ai_superweapon_long_${duel_name} PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:"
        LABELS "long;batch-only" TIMEOUT 1800)
endforeach()

add_library(eawr_soak STATIC soak_invariants.cpp soak_options.cpp)
target_link_libraries(eawr_soak PUBLIC eawr::sim)
target_compile_features(eawr_soak PUBLIC cxx_std_20)
eawr_target_project_warnings(eawr_soak)
add_executable(soak_unit_tests soak_unit_tests.cpp)
target_link_libraries(soak_unit_tests PRIVATE eawr_soak)
eawr_target_project_warnings(soak_unit_tests)
add_test(NAME soak_contracts COMMAND soak_unit_tests)

# The M2 battle with the AI on both sides, shared by the soak and the tag perturbation check.
add_library(eawr_m2_battle STATIC m2_battle.cpp)
target_link_libraries(eawr_m2_battle PUBLIC eawr::skirmish)
target_compile_features(eawr_m2_battle PUBLIC cxx_std_20)
eawr_target_project_warnings(eawr_m2_battle)

# Long FoC-AI battles with the AI on both sides (#615, #627): needs EAWR_EAW_GAME_ROOT. Seed 12 hit
# EAWR-SIM-0310 in FD-10's look-ahead share at tick 2469 before the guard; it must run past it. The
# invariants are the nightly soak's (tools/soak, docs/nightly-soak.md), not a merge gate, so this
# test runs without them.
add_executable(foc_soak_tests foc_soak_tests.cpp)
target_link_libraries(foc_soak_tests PRIVATE eawr::skirmish eawr::platform eawr_soak eawr_m2_battle)
target_compile_features(foc_soak_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(foc_soak_tests)
add_test(NAME foc_journal_overflow COMMAND foc_soak_tests --journal-regression)
add_test(NAME foc_soak_615 COMMAND foc_soak_tests --seeds 12 --ticks 2500 --no-invariants)
set_tests_properties(foc_soak_615 PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# #664 (space-fighters FM-20): an idle leader that sat on its hold point let a wingman run away. On
# the #605 start, seed 31 moves a craft at 40 times its maximum speed at tick 4391 without the fix;
# with it the speed and map invariants hold through tick 4500. Slot crowding and hull overlap are
# timed out here: they are the idle grid's (#687) and the ships'.
add_test(NAME foc_soak_664 COMMAND foc_soak_tests --seeds 31 --ticks 4500 --slot-ticks 1000000 --hull-ticks 1000000)
set_tests_properties(foc_soak_664 PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")

# The AI's scheduled work per tick (#957, SCH-04): counted from the goal system's journal, not timed.
# Under the staggered schedule no tick attaches more plans than its cap; the faithful schedule on the
# same seed does, so the check measures something. The M2
# start's first goal pass attaches four plans in one tick (about tick 380). Needs EAWR_EAW_GAME_ROOT.
add_test(NAME foc_schedule_957 COMMAND foc_soak_tests --seeds 1 --ticks 600 --no-invariants --check-schedule)
set_tests_properties(foc_schedule_957 PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")

# An AI ship with an enemy astern (#668): staged in the M2 battle, it keeps its heading until the
# AI orders it, and an attack order turns it at once. Needs EAWR_EAW_GAME_ROOT.
add_executable(foc_turn_tests foc_turn_tests.cpp)
target_link_libraries(foc_turn_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(foc_turn_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(foc_turn_tests)
add_test(NAME foc_ai_turn_668 COMMAND foc_turn_tests)
set_tests_properties(foc_ai_turn_668 PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")

# Tier labels (cmake/EawrTestTiers.cmake).
eawr_label_tests()


# The tag perturbation check (docs/tag-applied-check.md): a registry row's value changed in memory
# for one object type, the M2 battle run against the unchanged one. It runs nightly or on demand
# through tools/inventory/tag_applied_check.py, not as a merge gate.
add_executable(foc_tag_perturb
    foc_tag_perturb.cpp
    foc_tag_perturb_install.cpp
    foc_tag_perturb_run.cpp
    foc_tag_perturb_report.cpp
)
target_link_libraries(foc_tag_perturb PRIVATE eawr::skirmish eawr::platform eawr_m2_battle)
target_compile_features(foc_tag_perturb PRIVATE cxx_std_20)
eawr_target_project_warnings(foc_tag_perturb)

# Installed combat/motion replays are batch/release coverage, never a routine PR gate.
eawr_add_game_data_test(NAME installed_replay_recording
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/replay/record_installed.py"
        --program "$<TARGET_FILE:sim_headless>"
        --scenarios "${EAWR_SKIRMISH_FIXTURES}/installed"
        --out "${CMAKE_BINARY_DIR}/installed-replays" --check)
set_tests_properties(installed_replay_recording PROPERTIES
    LABELS "batch-only;installed-required;game-data" TIMEOUT 2400)

# #4589: a start that places a skipped unit type fails, the menus drop skipped types, the skip set binds into
# the match identity (no game data).
add_executable(skipped_types_tests skipped_types_tests.cpp)
target_link_libraries(skipped_types_tests PRIVATE eawr::skirmish)
target_compile_features(skipped_types_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(skipped_types_tests)
add_test(NAME skipped_types_contracts COMMAND skipped_types_tests)
# Sandbox policy v4 in the match identity: a v3 peer is refused naming the sandbox domain (no game data).
add_executable(skirmish_sandbox_identity_tests sandbox_identity_tests.cpp)
target_link_libraries(skirmish_sandbox_identity_tests PRIVATE eawr::skirmish eawr::script_authoritative)
target_compile_features(skirmish_sandbox_identity_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(skirmish_sandbox_identity_tests)
add_test(NAME skirmish_sandbox_identity_contracts COMMAND skirmish_sandbox_identity_tests)
add_executable(land_session_tests land_session_tests.cpp)
target_link_libraries(land_session_tests PRIVATE eawr::checkpoint eawr::skirmish eawr::platform eawr::ui_model eawr::presentation eawr::ui_data)
target_compile_features(land_session_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_session_tests)
add_test(NAME land_session_contracts COMMAND land_session_tests)
set_tests_properties(land_session_contracts PROPERTIES TIMEOUT 900)
add_executable(land_reinforce_tests land_reinforce_tests.cpp)
target_link_libraries(land_reinforce_tests PRIVATE eawr::checkpoint eawr::skirmish eawr::platform)
target_compile_features(land_reinforce_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_reinforce_tests)
add_test(NAME land_reinforce_contracts COMMAND land_reinforce_tests)
# #3224: the land environment pick and its saved state.
add_executable(land_environment_tests land_environment_tests.cpp)
target_link_libraries(land_environment_tests PRIVATE eawr::checkpoint eawr::skirmish eawr::platform)
target_compile_features(land_environment_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_environment_tests)
add_test(NAME land_environment_contracts COMMAND land_environment_tests)
add_executable(land_free_garrison_tests land_free_garrison_tests.cpp)
target_link_libraries(land_free_garrison_tests PRIVATE eawr::checkpoint eawr::skirmish eawr::platform)
target_compile_features(land_free_garrison_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_free_garrison_tests)
add_test(NAME land_free_garrison_contracts COMMAND land_free_garrison_tests)
add_executable(land_garrison_tests land_garrison_tests.cpp)
target_link_libraries(land_garrison_tests PRIVATE eawr::checkpoint eawr::skirmish eawr::platform)
target_compile_features(land_garrison_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_garrison_tests)
add_test(NAME land_garrison_contracts COMMAND land_garrison_tests)
set_tests_properties(land_garrison_contracts PROPERTIES TIMEOUT 900)
# WLAB-01..11, WLAB-77 (#3238, land abilities G1): the kind table, the gate, the timers and the land switch.
add_executable(land_ability_tests land_ability_tests.cpp)
target_link_libraries(land_ability_tests PRIVATE eawr::checkpoint eawr::skirmish eawr::platform)
target_compile_features(land_ability_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_ability_tests)
add_test(NAME land_ability_contracts COMMAND land_ability_tests)
add_test(NAME land_battlefield_modifier_contracts COMMAND land_ability_tests reveal)
add_test(NAME land_enhance_defense_contracts COMMAND land_ability_tests defense)
add_test(NAME land_combat_bonus_contracts COMMAND land_ability_tests combat)
add_test(NAME land_reveal_ping_contracts COMMAND land_ability_tests ping)
add_test(NAME land_targeted_invulnerability_contracts COMMAND land_ability_tests protection)
add_test(NAME land_force_healing_contracts COMMAND land_ability_tests healing)
add_test(NAME land_healing_hazard_contracts COMMAND land_ability_tests hazard)
add_test(NAME land_force_sight_contracts COMMAND land_ability_tests sight)
add_test(NAME land_targeted_repair_contracts COMMAND land_ability_tests repair)
set_tests_properties(land_ability_contracts PROPERTIES TIMEOUT 900)

eawr_add_game_data_test(NAME land_session_stock_map COMMAND land_session_tests --installed)
set_tests_properties(land_session_stock_map PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 1800)

# #3207 G1-b: the FoC AI host on a land session (workers, reverse order, checkpoint restore).
add_executable(land_ai_session_tests land_ai_session_tests.cpp)
target_link_libraries(land_ai_session_tests PRIVATE eawr::script_foc eawr::skirmish eawr::platform)
target_compile_features(land_ai_session_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_ai_session_tests)
add_test(NAME land_ai_session_contracts COMMAND land_ai_session_tests)
set_tests_properties(land_ai_session_contracts PROPERTIES TIMEOUT 300)

# #9238: XML-attached object scripts run in a land session (attach, pump, scripted death, workers, checkpoint).
add_executable(land_indigenous_tests land_indigenous_tests.cpp)
target_link_libraries(land_indigenous_tests PRIVATE eawr::checkpoint eawr::skirmish eawr::platform)
target_compile_features(land_indigenous_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_indigenous_tests)
add_test(NAME land_indigenous_contracts COMMAND land_indigenous_tests)

add_executable(land_object_script_tests land_object_script_tests.cpp)
target_link_libraries(land_object_script_tests PRIVATE eawr::script_foc eawr::skirmish eawr::platform)
target_compile_features(land_object_script_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_object_script_tests)
add_test(NAME land_object_script_contracts COMMAND land_object_script_tests)
set_tests_properties(land_object_script_contracts PROPERTIES TIMEOUT 300)

# #3212: the Lua garrison calls on a land session (queries, entry, exit, workers, checkpoint).
add_executable(land_garrison_script_tests land_garrison_script_tests.cpp)
target_link_libraries(land_garrison_script_tests PRIVATE eawr::script_foc eawr::skirmish eawr::platform)
target_compile_features(land_garrison_script_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_garrison_script_tests)
add_test(NAME land_garrison_script_contracts COMMAND land_garrison_script_tests)
set_tests_properties(land_garrison_script_contracts PROPERTIES TIMEOUT 300)

add_executable(land_object_script_stock_tests land_object_script_stock_tests.cpp)
target_link_libraries(land_object_script_stock_tests PRIVATE eawr::script_foc eawr::skirmish eawr::platform eawr::platform_live_ai)
target_compile_features(land_object_script_stock_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_object_script_stock_tests)
eawr_add_game_data_test(NAME land_object_script_stock COMMAND land_object_script_stock_tests --installed)
set_tests_properties(land_object_script_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data" TIMEOUT 1800)

add_executable(land_ai_plan_audit_tests land_ai_plan_audit.cpp)
target_link_libraries(land_ai_plan_audit_tests PRIVATE eawr::script_foc eawr::skirmish)
target_compile_features(land_ai_plan_audit_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_ai_plan_audit_tests)
eawr_add_game_data_test(NAME land_ai_plan_audit COMMAND land_ai_plan_audit_tests
    "${CMAKE_CURRENT_BINARY_DIR}/land-ai-plan-audit.txt")
set_tests_properties(land_ai_plan_audit PROPERTIES
    SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data" TIMEOUT 1800)


add_executable(land_ai_pad_tests land_ai_pad_tests.cpp)
target_link_libraries(land_ai_pad_tests PRIVATE eawr::script_foc eawr::skirmish eawr::platform)
target_compile_features(land_ai_pad_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_ai_pad_tests)
eawr_add_game_data_test(NAME land_ai_pad_build_stock COMMAND land_ai_pad_tests --installed)
set_tests_properties(land_ai_pad_build_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data" TIMEOUT 1800)

# The land AI trace (land_ai_trace.cpp): stock AI against stock AI on one stock land map,
# each lobby faction pair. Observation only: the smoke run checks that both AI players start and step; the baseline
# writes the ten-minute summaries under the build tree's land-ai-trace/ folder for comparison between land AI changes.
add_executable(land_ai_trace land_ai_trace.cpp)
target_link_libraries(land_ai_trace PRIVATE eawr::script_foc eawr::skirmish eawr::platform eawr::platform_live_ai)
target_compile_features(land_ai_trace PRIVATE cxx_std_20)
eawr_target_project_warnings(land_ai_trace)
eawr_add_game_data_test(NAME land_ai_trace_smoke COMMAND land_ai_trace
    "${CMAKE_CURRENT_BINARY_DIR}/land-ai-trace-smoke" --ticks=900 --check)
set_tests_properties(land_ai_trace_smoke PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data" TIMEOUT 1800)
foreach(pair Empire:Rebel Empire:Underworld Rebel:Underworld)
    string(REPLACE ":" "_" pair_name "${pair}")
    eawr_add_game_data_test(NAME land_ai_trace_baseline_${pair_name} COMMAND land_ai_trace
        "${CMAKE_CURRENT_BINARY_DIR}/land-ai-trace" --ticks=18000 --pairs=${pair} --check)
    set_tests_properties(land_ai_trace_baseline_${pair_name} PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:"
        LABELS "game-data;long;batch-only" TIMEOUT 7200)
endforeach()

add_executable(land_pad_approach_tests land_pad_approach_stock_tests.cpp)
target_link_libraries(land_pad_approach_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(land_pad_approach_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_pad_approach_tests)
eawr_add_game_data_test(NAME land_pad_approach_stock COMMAND land_pad_approach_tests --installed)
set_tests_properties(land_pad_approach_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data" TIMEOUT 1800)

add_executable(land_order_measure_tests land_order_measure_tests.cpp)
target_link_libraries(land_order_measure_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(land_order_measure_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_order_measure_tests)
eawr_add_game_data_test(NAME land_alderaan_heavy_tanks COMMAND land_order_measure_tests --path-battery alderaan heavy_tanks)
set_tests_properties(land_alderaan_heavy_tanks PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data;land" TIMEOUT 600)
# #5163: the short regression sample (group orders move and end near the legal click, single orders within 10% failures).
eawr_add_game_data_test(NAME land_order_sample_stock COMMAND land_order_measure_tests --installed --sample)
# The full #5163 measurement: single, group and army orders with the stock Naboo starting forces (batch only).
eawr_add_game_data_test(NAME land_order_measure_stock COMMAND land_order_measure_tests --installed)
set_tests_properties(land_order_measure_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data;land;batch-only" TIMEOUT 5400)
eawr_add_game_data_test(NAME land_path_battery_smoke COMMAND land_order_measure_tests --path-battery naboo smoke)
set_tests_properties(land_path_battery_smoke PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data;land" TIMEOUT 300)
eawr_add_game_data_test(NAME land_path_battery_capture_point COMMAND land_order_measure_tests --path-battery naboo reinforcement_point)
set_tests_properties(land_path_battery_capture_point PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data;land;batch-only" TIMEOUT 1800)
eawr_add_game_data_test(NAME land_shield_slot_capture_stock COMMAND land_order_measure_tests --path-battery naboo shield_slot)
set_tests_properties(land_shield_slot_capture_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data;land" TIMEOUT 300)
foreach(map IN ITEMS naboo tatooine endor)
    # Group orders traced member by member for the side-by-side comparison with the original.
    eawr_add_game_data_test(NAME land_path_group_${map} COMMAND land_order_measure_tests --path-battery ${map} group)
    set_tests_properties(land_path_group_${map} PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data;land;batch-only" TIMEOUT 3600)
    eawr_add_game_data_test(NAME land_path_battery_${map}_imperial_stormtrooper_squad
        COMMAND land_order_measure_tests --path-battery ${map} Imperial_Stormtrooper_Squad)
    eawr_add_game_data_test(NAME land_path_battery_${map}_imperial_heavy_scout_squad
        COMMAND land_order_measure_tests --path-battery ${map} Imperial_Heavy_Scout_Squad)
    eawr_add_game_data_test(NAME land_path_battery_${map}_imperial_armor_group
        COMMAND land_order_measure_tests --path-battery ${map} Imperial_Armor_Group)
    eawr_add_game_data_test(NAME land_path_battery_${map}_imperial_heavy_assault_company
        COMMAND land_order_measure_tests --path-battery ${map} Imperial_Heavy_Assault_Company)
    eawr_add_game_data_test(NAME land_path_battery_${map}_darth_team
        COMMAND land_order_measure_tests --path-battery ${map} Darth_Team)
    eawr_add_game_data_test(NAME land_path_battery_${map}_imperial_light_scout_squad
        COMMAND land_order_measure_tests --path-battery ${map} Imperial_Light_Scout_Squad)
    set_tests_properties(
        land_path_battery_${map}_imperial_stormtrooper_squad
        land_path_battery_${map}_imperial_heavy_scout_squad
        land_path_battery_${map}_imperial_armor_group
        land_path_battery_${map}_imperial_heavy_assault_company
        land_path_battery_${map}_darth_team
        land_path_battery_${map}_imperial_light_scout_squad
        PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data;land;batch-only" TIMEOUT 3600)
endforeach()
set_tests_properties(land_order_sample_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data" TIMEOUT 1800)
eawr_add_game_data_test(NAME land_m1_contact_orders COMMAND land_order_measure_tests --tank-contacts)
set_tests_properties(land_m1_contact_orders PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data;land" TIMEOUT 300)
eawr_add_game_data_test(NAME land_scout_corner_orders COMMAND land_order_measure_tests --scout-corners)
set_tests_properties(land_scout_corner_orders PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data;land" TIMEOUT 300)
# The full measurement (about 40 minutes) is a manual tool: configure with -DEAWR_LAND_MEASURE=ON to register it, then
# ctest -R land_order_measure_stock -V (windows_build.py ... --game-data --ctest-verbose keeps its tables in the test log).
option(EAWR_LAND_MEASURE "Register the manual land order measurement test (about 40 minutes, report only)" OFF)
if(EAWR_LAND_MEASURE)
    eawr_add_game_data_test(NAME land_order_measure_stock COMMAND land_order_measure_tests --installed)
    set_tests_properties(land_order_measure_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data" TIMEOUT 3600
        ENVIRONMENT "EAWR_LS_MEASURE_OUT=${CMAKE_CURRENT_BINARY_DIR}/land-order-measure.md")
endif()


add_executable(land_factory_buy_tests land_factory_buy_stock_tests.cpp)
target_link_libraries(land_factory_buy_tests PRIVATE eawr::skirmish eawr::platform eawr::ui_model eawr::presentation eawr::ui_data)
target_compile_features(land_factory_buy_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_factory_buy_tests)
eawr_add_game_data_test(NAME land_factory_buy_stock COMMAND land_factory_buy_tests --installed)
set_tests_properties(land_factory_buy_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data" TIMEOUT 1800)
eawr_add_game_data_test(NAME land_artillery_drop_stock COMMAND land_factory_buy_tests --artillery)
set_tests_properties(land_artillery_drop_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data" TIMEOUT 1800)

add_executable(land_ai_purchase_stock_tests land_ai_purchase_stock_tests.cpp)
target_link_libraries(land_ai_purchase_stock_tests PRIVATE eawr::script_foc eawr::skirmish eawr::platform eawr::platform_live_ai)
target_compile_features(land_ai_purchase_stock_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_ai_purchase_stock_tests)
eawr_add_game_data_test(NAME land_ai_purchase_stock COMMAND land_ai_purchase_stock_tests --installed)
set_tests_properties(land_ai_purchase_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data" TIMEOUT 1800)

add_executable(land_combat_tests land_combat_tests.cpp land_two_seat_tests.cpp)
target_link_libraries(land_combat_tests PRIVATE eawr::checkpoint eawr::skirmish eawr::platform eawr::net eawr::presentation)
target_compile_features(land_combat_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_combat_tests)
add_test(NAME land_combat_contracts COMMAND land_combat_tests)
set_tests_properties(land_combat_contracts PROPERTIES TIMEOUT 900)
add_test(NAME land_combat_stress COMMAND land_combat_tests --stress)
set_tests_properties(land_combat_stress PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)
eawr_add_game_data_test(NAME land_combat_stock_map COMMAND land_combat_tests --installed)
set_tests_properties(land_combat_stock_map PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 1800)
eawr_add_game_data_test(NAME land_walker_stock_map COMMAND land_combat_tests --installed-walker)
set_tests_properties(land_walker_stock_map PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 900)
eawr_add_game_data_test(NAME land_reorder_stock_map COMMAND land_combat_tests --installed-reorder)
set_tests_properties(land_reorder_stock_map PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 900)
eawr_add_game_data_test(NAME land_torpedo_stock_path COMMAND land_combat_tests --installed-torpedo)
set_tests_properties(land_torpedo_stock_path PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 900)
eawr_add_game_data_test(NAME land_grenade_stock_arc COMMAND land_combat_tests --installed-grenade)
set_tests_properties(land_grenade_stock_arc PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 900)
eawr_add_game_data_test(NAME land_thrown_bomb_stock COMMAND land_combat_tests --installed-bombs)
set_tests_properties(land_thrown_bomb_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 900)
eawr_add_game_data_test(NAME land_contact_reorder_stock_map COMMAND land_combat_tests --installed-contact-reorder)
set_tests_properties(land_contact_reorder_stock_map PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 900)
eawr_add_game_data_test(NAME land_mine_field_stock COMMAND land_combat_tests --installed-mines)
set_tests_properties(land_mine_field_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 900)

# LC-85..87: the land fog grid, reveal circle floor, regrow timer and the grid of every stock land map.
add_executable(land_fog_tests land_fog_tests.cpp)
target_link_libraries(land_fog_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(land_fog_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_fog_tests)
add_test(NAME land_fog_contracts COMMAND land_fog_tests)
eawr_add_game_data_test(NAME land_fog_stock_maps COMMAND land_fog_tests --installed)
set_tests_properties(land_fog_stock_maps PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 1800)

add_executable(land_reveal_tests land_reveal_tests.cpp)
target_link_libraries(land_reveal_tests PRIVATE eawr::skirmish eawr::platform)
target_compile_features(land_reveal_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_reveal_tests)
add_test(NAME land_reveal_contracts COMMAND land_reveal_tests)

add_executable(land_ai_company_types_tests land_ai_company_types_tests.cpp)
target_link_libraries(land_ai_company_types_tests PRIVATE eawr::script_foc eawr::skirmish eawr::platform)
target_compile_features(land_ai_company_types_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_ai_company_types_tests)
add_test(NAME land_ai_company_types_contracts COMMAND land_ai_company_types_tests)
set_tests_properties(land_ai_company_types_contracts PROPERTIES TIMEOUT 120)

add_executable(land_pad_loader_tests land_pad_loader_tests.cpp)
target_link_libraries(land_pad_loader_tests PRIVATE eawr::script_foc eawr::skirmish eawr::platform)
target_compile_features(land_pad_loader_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_pad_loader_tests)
add_test(NAME land_pad_loader_contracts COMMAND land_pad_loader_tests)

add_executable(land_start_tests land_start_tests.cpp)
target_link_libraries(land_start_tests PRIVATE eawr::skirmish eawr::platform eawr::checkpoint)
target_compile_features(land_start_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_start_tests)
add_test(NAME land_start_contracts COMMAND land_start_tests)
eawr_add_game_data_test(NAME land_start_stock_maps COMMAND land_start_tests --installed "${EAWR_SKIRMISH_FIXTURES}")
set_tests_properties(land_start_stock_maps PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 1800)
eawr_add_game_data_test(NAME land_start_stock_endor COMMAND land_start_tests --endor)
set_tests_properties(land_start_stock_endor PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 1800)
eawr_add_game_data_test(NAME land_start_stock_vehicles COMMAND land_start_tests --vehicles-only)
set_tests_properties(land_start_stock_vehicles PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 1800)
eawr_add_game_data_test(NAME land_start_remake_maps COMMAND land_start_tests --remake-maps)
set_tests_properties(land_start_remake_maps PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 1800)
eawr_add_game_data_test(NAME land_setup_read_memory COMMAND land_start_tests --setup-memory)
set_tests_properties(land_setup_read_memory PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 900 RUN_SERIAL TRUE)

add_executable(land_formation_tests land_formation_tests.cpp)
target_link_libraries(land_formation_tests PRIVATE eawr::checkpoint eawr::skirmish eawr::platform)
target_compile_features(land_formation_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(land_formation_tests)
add_test(NAME land_formation_contracts COMMAND land_formation_tests)
set_tests_properties(land_formation_contracts PROPERTIES TIMEOUT 900)
