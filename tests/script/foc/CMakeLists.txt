# The hosted FoC goal-system pieces (#449, docs/behaviour/foc-tactical-ai.md).
add_executable(foc_ai_contract_tests
    foc_ai_contract_tests.cpp
    foc_ai_contract_bindings_tests.cpp
    foc_ai_contract_economy_tests.cpp
    foc_ai_contract_tactical_tests.cpp
    foc_ai_contract_objects_tests.cpp
    foc_ai_contract_story_tests.cpp
    foc_ai_contract_planets_tests.cpp
    foc_ai_contract_tsw_tests.cpp
    foc_ai_contract_hint_radar_tests.cpp
    foc_ai_contract_space_field_tests.cpp
    foc_ai_contract_lookup_helpers_tests.cpp
    foc_ai_contract_presentation_calls_tests.cpp
    foc_ai_contract_evaluator_tests.cpp
    foc_ai_contract_build_tests.cpp
    foc_ai_contract_rules_tests.cpp
    foc_ai_contract_land_goals_tests.cpp)
target_link_libraries(foc_ai_contract_tests PRIVATE eawr::script_foc eawr::platform eawr::platform_live_ai eawr::skirmish eawr::units eawr::data eawr::vfs)
target_include_directories(foc_ai_contract_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/script/foc")
target_compile_features(foc_ai_contract_tests PRIVATE cxx_std_20)
# The layering-library test input is embedded at configure time (the test must not read a source path at run time).
set(EAWR_LAYERZ_FIXTURE_DIR "${PROJECT_SOURCE_DIR}/tests/fixtures/lua/eaw-layerz")
file(READ "${EAWR_LAYERZ_FIXTURE_DIR}/layermanager.lua" EAWR_LAYERZ_MANAGER)
file(READ "${EAWR_LAYERZ_FIXTURE_DIR}/configuration.lua" EAWR_LAYERZ_CONFIGURATION)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${EAWR_LAYERZ_FIXTURE_DIR}/layermanager.lua" "${EAWR_LAYERZ_FIXTURE_DIR}/configuration.lua")
configure_file("${CMAKE_CURRENT_LIST_DIR}/layerz_fixture.hpp.in" "${CMAKE_CURRENT_BINARY_DIR}/layerz_fixture.hpp" @ONLY)
target_include_directories(foc_ai_contract_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
eawr_target_project_warnings(foc_ai_contract_tests)
add_test(NAME foc_ai_contracts COMMAND foc_ai_contract_tests)
add_test(NAME foc_ai_reachable_target COMMAND foc_ai_contract_tests --reachable-target)
add_test(NAME foc_ai_script_evaluators COMMAND foc_ai_contract_tests --script-evaluators)
add_test(NAME foc_ai_object_build COMMAND foc_ai_contract_tests --object-build)
add_test(NAME foc_ai_land_goals COMMAND foc_ai_contract_tests --land-goals)
# WLAI-13..18: the stock land goal equations on a control point domination start of every lobby faction.
eawr_add_game_data_test(NAME foc_ai_land_goals_stock COMMAND foc_ai_contract_tests --installed-land-goals)
set_tests_properties(foc_ai_land_goals_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" LABELS "game-data" TIMEOUT 1800)
add_test(NAME foc_ai_galactic_freestore_stock COMMAND foc_ai_contract_tests --installed-galactic-freestore)
set_tests_properties(foc_ai_galactic_freestore_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
add_test(NAME foc_ai_tsw_plan_stock COMMAND foc_ai_contract_tests --installed-tsw-plan)
set_tests_properties(foc_ai_tsw_plan_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
add_test(NAME foc_object_scripts COMMAND foc_ai_contract_tests --object-scripts)
add_test(NAME foc_object_scripts_stock COMMAND foc_ai_contract_tests --stock-object-scripts)
set_tests_properties(foc_object_scripts_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")
# TL-29: an installed mod's own build pad script (needs EAWR_EAW_GAME_ROOT and the workshop mod).
eawr_add_game_data_test(NAME foc_object_scripts_mod_pad COMMAND foc_ai_contract_tests --installed-mod-pad-script 1397421866)
set_tests_properties(foc_object_scripts_mod_pad PROPERTIES LABELS "game-data;mod-data" TIMEOUT 900)

add_executable(foc_ai_equation_scratch_tests ai_equation_scratch_tests.cpp)
target_link_libraries(foc_ai_equation_scratch_tests PRIVATE eawr::script_foc eawr::platform)
target_include_directories(foc_ai_equation_scratch_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/script/foc")
target_compile_features(foc_ai_equation_scratch_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(foc_ai_equation_scratch_tests)
add_test(NAME foc_ai_equation_scratch COMMAND foc_ai_equation_scratch_tests)

add_executable(foc_ai_lone_craft_tests ai_lone_craft_tests.cpp)
target_link_libraries(foc_ai_lone_craft_tests PRIVATE eawr::script_foc eawr::platform)
target_include_directories(foc_ai_lone_craft_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/script/foc")
target_compile_features(foc_ai_lone_craft_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(foc_ai_lone_craft_tests)
add_test(NAME foc_ai_lone_craft COMMAND foc_ai_lone_craft_tests)

add_executable(foc_ai_held_rider_tests ai_held_rider_tests.cpp)
target_link_libraries(foc_ai_held_rider_tests PRIVATE eawr::script_foc eawr::platform)
target_include_directories(foc_ai_held_rider_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/script/foc")
target_compile_features(foc_ai_held_rider_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(foc_ai_held_rider_tests)
add_test(NAME foc_ai_held_rider COMMAND foc_ai_held_rider_tests)

add_executable(foc_ai_cell_fog_tests ai_cell_fog_tests.cpp)
target_link_libraries(foc_ai_cell_fog_tests PRIVATE eawr::script_foc eawr::platform eawr::skirmish)
target_include_directories(foc_ai_cell_fog_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/script/foc")
target_compile_features(foc_ai_cell_fog_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(foc_ai_cell_fog_tests)
add_test(NAME foc_ai_cell_fog COMMAND foc_ai_cell_fog_tests)

add_executable(foc_ai_land_perception_tests ai_land_perception_tests.cpp)
target_link_libraries(foc_ai_land_perception_tests PRIVATE eawr::script_foc eawr::platform eawr::skirmish)
target_include_directories(foc_ai_land_perception_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/script/foc")
target_compile_features(foc_ai_land_perception_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(foc_ai_land_perception_tests)
add_test(NAME foc_ai_land_perception COMMAND foc_ai_land_perception_tests)

add_executable(foc_contrast_module_admission_tests contrast_module_admission_tests.cpp)
target_link_libraries(foc_contrast_module_admission_tests PRIVATE eawr::script_foc eawr::platform eawr::vfs)
target_include_directories(foc_contrast_module_admission_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/script/foc")
target_compile_features(foc_contrast_module_admission_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(foc_contrast_module_admission_tests)
add_test(NAME foc_contrast_module_admission COMMAND foc_contrast_module_admission_tests)

# Tier labels (cmake/EawrTestTiers.cmake).
eawr_label_tests()
eawr_verify_script_hash_reuse_tests(ALL)
