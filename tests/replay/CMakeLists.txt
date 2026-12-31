find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)

add_executable(tactical_station_upgrade_tests station_upgrade_tests.cpp station_allocations.cpp
    station_garrison_tests.cpp station_production_tests.cpp)
target_link_libraries(tactical_station_upgrade_tests PRIVATE eawr::sim eawr::platform eawr::ui_model)
target_compile_features(tactical_station_upgrade_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_station_upgrade_tests)
add_test(NAME tactical_station_upgrade_contracts COMMAND tactical_station_upgrade_tests)

add_executable(replay_contract_tests replay_tests.cpp)
target_link_libraries(replay_contract_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(replay_contract_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(replay_contract_tests)

set(EAWR_REPLAY_FIXTURES "${CMAKE_CURRENT_LIST_DIR}/fixtures")

# Shared FT-06 / MP-E1 harness; galactic adapters include tests/support/lockstep_loopback.hpp.
add_executable(tactical_lockstep_loopback_tests lockstep_loopback_tests.cpp)
target_link_libraries(tactical_lockstep_loopback_tests PRIVATE eawr::sim eawr::platform eawr::script_authoritative)
target_compile_features(tactical_lockstep_loopback_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_lockstep_loopback_tests)
add_test(NAME tactical_lockstep_loopback COMMAND tactical_lockstep_loopback_tests
    "${EAWR_REPLAY_FIXTURES}" "${PROJECT_SOURCE_DIR}/tests/skirmish/fixtures" "${PROJECT_SOURCE_DIR}/tests/fidelity/fixtures"
    --artifacts "${PROJECT_BINARY_DIR}/loopback-artifacts")

add_executable(tactical_debug_command_tests debug_command_tests.cpp)
target_link_libraries(tactical_debug_command_tests PRIVATE eawr::sim eawr::platform eawr::checkpoint)
target_compile_features(tactical_debug_command_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_debug_command_tests)
add_test(NAME tactical_debug_command_contracts COMMAND tactical_debug_command_tests "${EAWR_REPLAY_FIXTURES}")

add_executable(tactical_contract_tests tactical_tests.cpp)
target_link_libraries(tactical_contract_tests PRIVATE eawr::sim eawr::platform eawr::script_authoritative)
target_compile_features(tactical_contract_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_contract_tests)
add_test(
    NAME tactical_replay_contracts
    COMMAND tactical_contract_tests "${EAWR_REPLAY_FIXTURES}"
)
add_test(NAME tactical_beacon_contracts COMMAND tactical_contract_tests --beacon-only)
add_executable(tactical_space_tests space_tests.cpp)
target_link_libraries(tactical_space_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_space_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_space_tests)
add_test(
    NAME tactical_space_contracts
    COMMAND tactical_space_tests "${EAWR_REPLAY_FIXTURES}"
)
add_executable(tactical_squadron_fog_tests squadron_fog_tests.cpp)
target_link_libraries(tactical_squadron_fog_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_squadron_fog_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_squadron_fog_tests)
add_test(
    NAME tactical_squadron_fog_contracts
    COMMAND tactical_squadron_fog_tests
)
add_executable(tactical_durability_tests durability_tests.cpp)
target_link_libraries(tactical_durability_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_durability_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_durability_tests)
add_test(
    NAME tactical_durability_contracts
    COMMAND tactical_durability_tests "${EAWR_REPLAY_FIXTURES}"
)
# #76: unit abilities (DEFEND, TURBO, POWER_TO_WEAPONS, SPOILER_LOCK).
add_executable(tactical_ability_tests ability_tests.cpp
    ability_rules_tests.cpp
    ability_special_tests.cpp
    ability_hero_tests.cpp
    ability_super_laser_tests.cpp
    ability_defence_tests.cpp
    ability_support_tests.cpp)
target_link_libraries(tactical_ability_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_ability_tests PRIVATE cxx_std_20)
add_test(NAME tactical_mod_loadability_contracts COMMAND tactical_ability_tests --mod-loadability)
add_test(NAME tactical_beams_lifecycle_contracts COMMAND tactical_ability_tests --beams)
# FO-11 with the Remake chain own units (an HMP gunship and a Vulture droid squadron on one move order).
add_executable(tactical_remake_squadron_move_tests remake_squadron_move_tests.cpp)
target_link_libraries(tactical_remake_squadron_move_tests PRIVATE eawr::units eawr::scene eawr::platform)
target_compile_features(tactical_remake_squadron_move_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_remake_squadron_move_tests)
add_test(NAME tactical_remake_squadron_move COMMAND tactical_remake_squadron_move_tests)
set_tests_properties(tactical_remake_squadron_move PROPERTIES SKIP_RETURN_CODE 77)
add_executable(tactical_deploy_squad_tests deploy_squad_tests.cpp)
target_link_libraries(tactical_deploy_squad_tests PRIVATE eawr::units eawr::scene eawr::platform)
target_compile_features(tactical_deploy_squad_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_deploy_squad_tests)
add_test(NAME tactical_deploy_squad_contracts COMMAND tactical_deploy_squad_tests)
eawr_add_game_data_test(NAME tactical_deploy_squad_installed COMMAND tactical_deploy_squad_tests --installed)
eawr_add_game_data_test(NAME tactical_deploy_squad_mod COMMAND tactical_deploy_squad_tests
    --installed-workshop Gladiator_Class_Destroyer 2712013423)
eawr_target_project_warnings(tactical_ability_tests)
add_test(
    NAME tactical_ability_contracts
    COMMAND tactical_ability_tests
)
set_tests_properties(tactical_ability_contracts PROPERTIES TIMEOUT 600)
add_test(
    NAME tactical_stealth
    COMMAND tactical_ability_tests --stealth
)
# #3644 A1: the object-turn world seam, with a synthetic provider.
add_executable(tactical_object_turn_tests object_turn_tests.cpp)
target_link_libraries(tactical_object_turn_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_object_turn_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_object_turn_tests)
add_test(
    NAME tactical_object_turn_contracts
    COMMAND tactical_object_turn_tests
)
# #530: skirmish purchasing (credits, build queues, hyperspace arrival).
add_executable(tactical_economy_tests economy_tests.cpp
    economy_purchase_tests.cpp
    economy_complete_tests.cpp
    economy_arrival_tests.cpp)
target_link_libraries(tactical_economy_tests PRIVATE eawr::sim eawr::platform eawr::checkpoint)
target_compile_features(tactical_economy_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_economy_tests)
add_test(
    NAME tactical_economy_contracts
    COMMAND tactical_economy_tests
  )
  add_test(
    NAME skirmish_attract_vertical_arrival_blocker
    COMMAND tactical_economy_tests --vertical-arrival-blocker
  )
# #77: fixed-force victory and defeat.
add_executable(tactical_pads_tests pads_tests.cpp)
target_link_libraries(tactical_pads_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_pads_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_pads_tests)
add_test(NAME tactical_pad_contracts COMMAND tactical_pads_tests)

# #77: fixed-force victory and defeat.
add_executable(tactical_victory_tests victory_tests.cpp)
target_link_libraries(tactical_victory_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_victory_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_victory_tests)
add_test(
    NAME tactical_victory_contracts
    COMMAND tactical_victory_tests "${EAWR_REPLAY_FIXTURES}"
)
add_executable(tactical_motion_tests motion_tests.cpp)
target_link_libraries(tactical_motion_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_motion_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_motion_tests)
add_test(
    NAME tactical_motion_contracts
    COMMAND tactical_motion_tests "${EAWR_REPLAY_FIXTURES}"
)
# #71: the space path finder and tracking layers.
add_executable(tactical_pathfind_tests pathfind_tests.cpp)
target_link_libraries(tactical_pathfind_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_pathfind_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_pathfind_tests)
add_test(
    NAME tactical_pathfind_contracts
    COMMAND tactical_pathfind_tests "${EAWR_REPLAY_FIXTURES}"
)
# #520: the path search's work, pinned per search (counts, not time).
add_executable(tactical_path_cost_tests path_cost_tests.cpp)
target_link_libraries(tactical_path_cost_tests PRIVATE eawr::sim)
target_compile_features(tactical_path_cost_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_path_cost_tests)
add_test(NAME tactical_path_cost_contracts COMMAND tactical_path_cost_tests "${EAWR_REPLAY_FIXTURES}")
# #344: group moves (FoC's space movement coordinator).
add_executable(tactical_formation_tests formation_tests.cpp
    formation_slots_tests.cpp
    formation_search_tests.cpp
    formation_bounds_tests.cpp)
target_link_libraries(tactical_formation_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_formation_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_formation_tests)
add_test(
    NAME tactical_formation_contracts
    COMMAND tactical_formation_tests
)

add_executable(tactical_inactive_beams_formation_tests inactive_beams_formation_tests.cpp)
target_link_libraries(tactical_inactive_beams_formation_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_inactive_beams_formation_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_inactive_beams_formation_tests)
add_test(NAME tactical_inactive_beams_formation_contracts COMMAND tactical_inactive_beams_formation_tests)
# #75: fighter squadrons (hangars, the fighter locomotor, squadron targets).
add_executable(tactical_fighter_tests fighter_tests.cpp
    fighter_spawner_tests.cpp
    fighter_orders_tests.cpp
    fighter_chase_tests.cpp
    fighter_scans_tests.cpp
    fighter_scans_targeting_tests.cpp
    fighter_scans_destination_tests.cpp
    fighter_scans_grid_tests.cpp
    fighter_lost_target_tests.cpp
    fighter_attract_tests.cpp)
target_link_libraries(tactical_fighter_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_fighter_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_fighter_tests)
add_test(
    NAME tactical_fighter_contracts
    COMMAND tactical_fighter_tests
)
# #447: spin-away deaths of fighters.
add_executable(tactical_fighter_death_tests fighter_death_tests.cpp)
target_link_libraries(tactical_fighter_death_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_fighter_death_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_fighter_death_tests)
add_test(
    NAME tactical_fighter_death_contracts
    COMMAND tactical_fighter_death_tests
)
# #479: how a squadron flies (space-fighters C-18 to C-21: no slip, banking, the loop, formation bank).
add_executable(tactical_flight_tests flight_tests.cpp)
target_link_libraries(tactical_flight_tests PRIVATE eawr::sim)
target_compile_features(tactical_flight_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_flight_tests)
add_test(
    NAME tactical_flight_contracts
    COMMAND tactical_flight_tests
)
# #457: squadron dogfights (space-fighters FD rules).
add_executable(tactical_dogfight_tests dogfight_tests.cpp
    dogfight_chase_tests.cpp
    dogfight_order_tests.cpp)
target_link_libraries(tactical_dogfight_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_dogfight_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_dogfight_tests)
add_test(
    NAME tactical_dogfight_contracts
    COMMAND tactical_dogfight_tests
)
# #893: chase indexing agrees with the old scan, with deterministic work budgets.
add_executable(tactical_chase_candidates_tests chase_candidates_tests.cpp)
target_link_libraries(tactical_chase_candidates_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_chase_candidates_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_chase_candidates_tests)
add_test(NAME tactical_chase_candidates_contracts COMMAND tactical_chase_candidates_tests)

# #469: the target scans' collection trees (space-targeting CO-01 to CO-12).
add_executable(tactical_collection_tests collection_tests.cpp)
target_link_libraries(tactical_collection_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_collection_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_collection_tests)
add_test(
    NAME tactical_collection_contracts
    COMMAND tactical_collection_tests
)
# The tick's teardown phase: partitioned release of the survivors' heap memory (work counts, not timing).
add_executable(tactical_teardown_release_tests teardown_release_tests.cpp)
target_link_libraries(tactical_teardown_release_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_teardown_release_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_teardown_release_tests)
add_test(
    NAME tactical_teardown_release_contracts
    COMMAND tactical_teardown_release_tests
)
# #80: the viewer's live session (own thread, #276 pool) against the headless goldens.
add_executable(tactical_live_session_tests live_session_tests.cpp)
target_link_libraries(tactical_live_session_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_live_session_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_live_session_tests)
add_test(
    NAME tactical_live_session_contracts
    COMMAND tactical_live_session_tests "${EAWR_REPLAY_FIXTURES}"
)
# Skirmish battle saves in a live session: save at a tick, load it, continue with equal hashes (1 and 8 workers).
add_executable(live_save_tests live_save_tests.cpp)
target_link_libraries(live_save_tests PRIVATE eawr::checkpoint eawr::platform eawr::ui_model)
target_compile_features(live_save_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(live_save_tests)
add_test(NAME live_save_contracts COMMAND live_save_tests "${EAWR_REPLAY_FIXTURES}")
# sim_headless --live-save-continue: the hash and section comparisons it reports.
add_executable(sim_headless_save_compare_tests sim_headless_save_compare_tests.cpp)
target_link_libraries(sim_headless_save_compare_tests PRIVATE eawr::checkpoint)
target_include_directories(sim_headless_save_compare_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/sim_headless")
target_compile_features(sim_headless_save_compare_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(sim_headless_save_compare_tests)
add_test(NAME sim_headless_save_compare_contracts COMMAND sim_headless_save_compare_tests)
add_test(
    NAME tactical_replay_oracle_fixtures
    COMMAND "${Python3_EXECUTABLE}" "${EAWR_REPLAY_FIXTURES}/generate_tactical_fixture.py" --check
)
add_test(
    NAME replay_contracts
    COMMAND replay_contract_tests "${EAWR_REPLAY_FIXTURES}"
)

add_executable(publish_files_tests publish_files_tests.cpp)
target_link_libraries(publish_files_tests PRIVATE eawr::platform)
target_compile_features(publish_files_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(publish_files_tests)
add_test(NAME sim_headless_output_publication COMMAND publish_files_tests)
add_test(
    NAME sim_headless_replay_contract
    COMMAND
        "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_cli.py"
        --program "$<TARGET_FILE:sim_headless>"
        --fixtures "${EAWR_REPLAY_FIXTURES}"
)
# The synthetic large battle agrees on every tick's state hash for 1, 2, 4, 8 and the
# hardware worker count (docs/simulation.md, phase map).
add_test(
    NAME sim_bench_worker_equality
    COMMAND sim_bench --units 1500 --ticks 6 --warmup 2 --repeat 1
)
# Fog-enabled synthetic battle: preserve worker equality with the grid active.
add_test(
    NAME sim_bench_fog_worker_equality
    COMMAND sim_bench --units 1500 --ticks 6 --warmup 2 --repeat 1 --fog on --hash on
)
add_test(
    NAME replay_hash_comparator_contracts
    COMMAND
        "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_compare_replay_hashes.py"
        --tool "${CMAKE_CURRENT_LIST_DIR}/../../tools/compare_replay_hashes.py"
)
add_test(NAME replay_compiler_matrix_contracts
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_replay_compiler_matrix.py")

set(EAWR_REPLAY_EVIDENCE_DIR "${CMAKE_BINARY_DIR}/replay-evidence")
# The skirmish fixture carries a match identity, so its evidence run needs a game root (EAWR-MATCH-0002).
# CI hands the runner's verified mirror in through EAWR_CI_GAME_ROOT; without it the target fails visibly.
set(EAWR_REPLAY_EVIDENCE_GAME_ROOT_ARGS "")
if(NOT "$ENV{EAWR_CI_GAME_ROOT}" STREQUAL "")
    set(EAWR_REPLAY_EVIDENCE_GAME_ROOT_ARGS --game-root "$ENV{EAWR_CI_GAME_ROOT}")
endif()
add_custom_target(
    replay_evidence
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${EAWR_REPLAY_EVIDENCE_DIR}"
    COMMAND
        "$<TARGET_FILE:sim_headless>"
        --replay "${EAWR_REPLAY_FIXTURES}/original-v1.eawr-replay"
        --hash-out "${EAWR_REPLAY_EVIDENCE_DIR}/workers-1.csv"
        --workers 1
    COMMAND
        "$<TARGET_FILE:sim_headless>"
        --replay "${EAWR_REPLAY_FIXTURES}/original-v1.eawr-replay"
        --hash-out "${EAWR_REPLAY_EVIDENCE_DIR}/workers-2.csv"
        --workers 2
    COMMAND
        "$<TARGET_FILE:sim_headless>"
        --replay "${EAWR_REPLAY_FIXTURES}/original-v1.eawr-replay"
        --hash-out "${EAWR_REPLAY_EVIDENCE_DIR}/workers-4.csv"
        --workers 4
    DEPENDS sim_headless
    VERBATIM
)

# Keep v1 evidence and add the complete tactical presentation/command bundle.
foreach(workers IN ITEMS 1 2 4)
    add_custom_command(TARGET replay_evidence POST_BUILD
        COMMAND "$<TARGET_FILE:sim_headless>"
            --replay "${EAWR_REPLAY_FIXTURES}/tactical-v2.eawr-replay"
            --hash-out "${EAWR_REPLAY_EVIDENCE_DIR}/tactical-v2-workers-${workers}.hashes.csv"
            --events-out "${EAWR_REPLAY_EVIDENCE_DIR}/tactical-v2-workers-${workers}.events.csv"
            --snapshot-out "${EAWR_REPLAY_EVIDENCE_DIR}/tactical-v2-workers-${workers}.snapshots.csv"
            --workers ${workers}
        COMMAND "$<TARGET_FILE:sim_headless>"
            --replay "${PROJECT_SOURCE_DIR}/tests/skirmish/fixtures/m2-start.eawr-replay"
            --hash-out "${EAWR_REPLAY_EVIDENCE_DIR}/skirmish-workers-${workers}.hashes.csv"
            --snapshot-out "${EAWR_REPLAY_EVIDENCE_DIR}/skirmish-workers-${workers}.snapshots.csv"
            --census-out "${EAWR_REPLAY_EVIDENCE_DIR}/skirmish-workers-${workers}.census.json"
            --workers ${workers}
            ${EAWR_REPLAY_EVIDENCE_GAME_ROOT_ARGS}
        VERBATIM)
endforeach()
add_executable(tactical_health_warning_tests health_warning_tests.cpp)
target_link_libraries(tactical_health_warning_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_health_warning_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_health_warning_tests)
add_test(NAME tactical_health_warning_contracts COMMAND tactical_health_warning_tests)

add_executable(tactical_damage_tests
    damage_tests.cpp
    damage_shields_tests.cpp
    damage_hits_tests.cpp
    damage_missile_tests.cpp
    damage_difficulty_tests.cpp
)
target_link_libraries(tactical_damage_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_damage_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_damage_tests)
add_test(
    NAME tactical_damage_contracts
    COMMAND tactical_damage_tests "${EAWR_REPLAY_FIXTURES}"
)
add_executable(tactical_ion_tests ion_tests.cpp)
add_executable(tactical_blast_tests blast_tests.cpp)
target_link_libraries(tactical_blast_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_blast_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_blast_tests)
add_test(NAME tactical_blast_contracts COMMAND tactical_blast_tests)
add_executable(tactical_rocket_tests rocket_tests.cpp)
target_link_libraries(tactical_rocket_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_rocket_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_rocket_tests)
add_test(NAME tactical_rocket_contracts COMMAND tactical_rocket_tests)
target_link_libraries(tactical_ion_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_ion_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_ion_tests)
add_test(
    NAME tactical_ion_contracts
    COMMAND tactical_ion_tests
)
add_executable(tactical_ion_shot_tests ion_shot_tests.cpp)
add_executable(tactical_lucky_shot_tests lucky_shot_tests.cpp ../units/unit_tables_fixture.cpp)
target_link_libraries(tactical_lucky_shot_tests PRIVATE eawr::units eawr::sim eawr::platform)
target_compile_features(tactical_lucky_shot_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_lucky_shot_tests)
add_test(NAME tactical_lucky_shot_contracts COMMAND tactical_lucky_shot_tests)
eawr_add_game_data_test(NAME tactical_lucky_shot_installed COMMAND tactical_lucky_shot_tests --installed)
target_link_libraries(tactical_ion_shot_tests PRIVATE eawr::sim eawr::platform eawr::script_foc)
target_include_directories(tactical_ion_shot_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/script/foc")
target_compile_features(tactical_ion_shot_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_ion_shot_tests)
add_test(
    NAME tactical_ion_shot_contracts
    COMMAND tactical_ion_shot_tests
)
add_executable(tactical_combat_tests
    combat_tests.cpp
    combat_targeting_tests.cpp
    combat_aim_tests.cpp
    combat_orders_tests.cpp
    combat_rules_tests.cpp
)
target_link_libraries(tactical_combat_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_combat_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_combat_tests)
add_test(
    NAME tactical_combat_contracts
    COMMAND tactical_combat_tests "${EAWR_REPLAY_FIXTURES}" "${PROJECT_SOURCE_DIR}/tests/behaviour/space-targeting-cases.json"
)

add_executable(tactical_tsw_tests tsw_tests.cpp)
target_link_libraries(tactical_tsw_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_tsw_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_tsw_tests)
add_test(
    NAME tactical_tsw_contracts
    COMMAND tactical_tsw_tests
)

add_executable(tactical_hotpath_tests hotpath_tests.cpp)
target_link_libraries(tactical_hotpath_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_hotpath_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_hotpath_tests)
add_test(NAME tactical_hotpath_contracts COMMAND tactical_hotpath_tests)

# Tier labels (cmake/EawrTestTiers.cmake).
add_test(NAME replay_independent_acceptance_contract
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/acceptance/test_p004_acceptance.py"
            --program "$<TARGET_FILE:sim_headless>"
            --fixtures "${EAWR_REPLAY_FIXTURES}"
            --audit "${EAWR_REPLAY_FIXTURES}/original-v1.audit.json"
            --comparator "${PROJECT_SOURCE_DIR}/tools/compare_replay_hashes.py")

add_test(NAME python_replay_compare_installed
    COMMAND "${Python3_EXECUTABLE}" -m pytest -q "${CMAKE_CURRENT_SOURCE_DIR}/test_compare_installed.py"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
add_test(NAME python_replay_record_installed
    COMMAND "${Python3_EXECUTABLE}" -m pytest -q "${CMAKE_CURRENT_SOURCE_DIR}/test_record_installed.py"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")

eawr_label_tests()

add_executable(tactical_destruction_survivor_tests destruction_survivor_tests.cpp)
target_link_libraries(tactical_destruction_survivor_tests PRIVATE eawr::sim eawr::platform)
target_compile_features(tactical_destruction_survivor_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tactical_destruction_survivor_tests)
add_test(NAME tactical_destruction_survivor_contracts COMMAND tactical_destruction_survivor_tests)
eawr_verify_script_hash_reuse_tests(ALL)
