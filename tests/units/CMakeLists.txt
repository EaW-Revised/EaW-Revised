add_executable(unit_tables_tests unit_tables_tests.cpp
    unit_tables_fixture.cpp
    unit_tables_synthetic_tests.cpp
    unit_tables_synthetic_weapons_tests.cpp
    unit_tables_ability_limits_tests.cpp
    unit_tables_class_label_tests.cpp
    unit_tables_synthetic_loader_tests.cpp
    unit_tables_synthetic_identity_tests.cpp
    unit_tables_domain_tests.cpp
    unit_tables_land_tests.cpp
    unit_tables_foc_tests.cpp
    unit_tables_foc_defence_tests.cpp
    unit_tables_foc_weapons_tests.cpp
    unit_tables_foc_world_tests.cpp
    unit_tables_foc_priority_tests.cpp
    unit_tables_index_tests.cpp
    unit_tables_decode_crew_tests.cpp
    unit_tables_index_installed_tests.cpp)
target_link_libraries(unit_tables_tests PRIVATE eawr::units eawr::campaign eawr::platform_live_ai eawr::skirmish eawr::ui_model)
target_compile_definitions(unit_tables_tests PRIVATE EAWR_UNIT_PINNED_REPLAY="${PROJECT_SOURCE_DIR}/tests/skirmish/fixtures/m2-start.eawr-replay"
    EAWR_UNIT_OLDER_EDITIONS="${PROJECT_SOURCE_DIR}/tests/skirmish/fixtures/units-identity-gog-disc.txt")
target_compile_features(unit_tables_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(unit_tables_tests)
add_test(NAME unit_tables_contracts COMMAND unit_tables_tests)
add_test(NAME unit_mod_loadability_contracts COMMAND unit_tables_tests --mod-loadability)
add_test(NAME unit_class_label_contracts COMMAND unit_tables_tests --class-labels)
add_test(NAME unit_land_static_contracts COMMAND unit_tables_tests --land-companies)
add_test(NAME unit_remake_combat_guard COMMAND unit_tables_tests --remake-combat-guard)
set_tests_properties(unit_remake_combat_guard PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME unit_remake_ally_shipyard COMMAND unit_tables_tests --remake-ally-shipyard)
set_tests_properties(unit_remake_ally_shipyard PROPERTIES SKIP_RETURN_CODE 77)
eawr_add_game_data_test(NAME unit_tables_installed_contracts COMMAND unit_tables_tests --installed)
eawr_add_game_data_test(NAME unit_fire_bones_installed COMMAND unit_tables_tests --fire-bones-installed)
add_test(NAME unit_space_population COMMAND unit_tables_tests --space-population)
add_test(NAME unit_formation_deceleration_contracts COMMAND unit_tables_tests --formation-deceleration)
eawr_add_game_data_test(NAME unit_formation_deceleration_installed_contracts
    COMMAND unit_tables_tests --formation-deceleration-installed)
add_test(NAME unit_object_script_resolution COMMAND unit_tables_tests --object-scripts)
eawr_add_game_data_test(NAME unit_tables_name_index_stock COMMAND unit_tables_tests --name-index-stock)
add_test(NAME unit_tables_name_index_mod COMMAND unit_tables_tests --name-index-mod)
set_tests_properties(unit_tables_name_index_mod PROPERTIES SKIP_RETURN_CODE 77)
eawr_add_game_data_test(NAME unit_script_named_stock COMMAND unit_tables_tests --script-named-stock)
add_test(NAME unit_script_named_mod COMMAND unit_tables_tests --script-named-mod)
set_tests_properties(unit_script_named_mod PROPERTIES SKIP_RETURN_CODE 77)
eawr_add_game_data_test(NAME unit_fleet_stock COMMAND unit_tables_tests --fleet-stock)
add_test(NAME unit_fleet_remake COMMAND unit_tables_tests --fleet-remake)
set_tests_properties(unit_fleet_remake PROPERTIES SKIP_RETURN_CODE 77 LABELS mod-data)
eawr_add_game_data_test(NAME unit_ability_lists_stock COMMAND unit_tables_tests --ability-lists-stock)
add_test(NAME unit_ability_lists_remake COMMAND unit_tables_tests --ability-lists-remake)
set_tests_properties(unit_ability_lists_remake PROPERTIES SKIP_RETURN_CODE 77)
eawr_add_game_data_test(NAME unit_tables_name_index_gc_stock COMMAND unit_tables_tests --name-index-gc-stock)
add_test(NAME unit_tables_name_index_gc_mod COMMAND unit_tables_tests --name-index-gc-mod)
set_tests_properties(unit_tables_name_index_gc_mod PROPERTIES SKIP_RETURN_CODE 77)

# RCC-031: the types a console spawn creates in a space battle.
add_executable(unit_space_body_tests unit_tables_space_body_tests.cpp unit_tables_fixture.cpp)
target_link_libraries(unit_space_body_tests PRIVATE eawr::units eawr::scene)
target_compile_features(unit_space_body_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(unit_space_body_tests)
add_test(NAME unit_space_bodies_contracts COMMAND unit_space_body_tests)
eawr_add_game_data_test(NAME unit_space_bodies_stock COMMAND unit_space_body_tests --stock)
add_test(NAME unit_space_bodies_mod COMMAND unit_space_body_tests --mod)
set_tests_properties(unit_space_bodies_mod PROPERTIES SKIP_RETURN_CODE 77 LABELS mod-data)

add_executable(unit_tables_retail_int_tests unit_tables_retail_int_tests.cpp unit_tables_fixture.cpp)
target_link_libraries(unit_tables_retail_int_tests PRIVATE eawr::units)
target_compile_features(unit_tables_retail_int_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(unit_tables_retail_int_tests)
add_test(NAME unit_tables_retail_int_contracts COMMAND unit_tables_retail_int_tests)

add_executable(unit_tables_retail_float_tests unit_tables_retail_float_tests.cpp unit_tables_fixture.cpp)
target_link_libraries(unit_tables_retail_float_tests PRIVATE eawr::units eawr::skirmish)
target_compile_features(unit_tables_retail_float_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(unit_tables_retail_float_tests)
add_test(NAME unit_tables_retail_float_boundary COMMAND unit_tables_retail_float_tests)
add_test(NAME xml_value_leniency_corpus COMMAND unit_tables_retail_float_tests --corpus)
add_test(NAME unit_tables_retail_constants_boundary COMMAND unit_tables_retail_float_tests --constants)
add_test(NAME unit_tables_retail_nested_boundary COMMAND unit_tables_retail_float_tests --nested)
add_test(NAME unit_tables_retail_integer_fraction COMMAND unit_tables_retail_float_tests --whole)
add_test(NAME unit_tables_retail_reach_combat_squadron COMMAND unit_tables_retail_float_tests --reach)

add_executable(simulation_model_tests simulation_model_tests.cpp unit_tables_fixture.cpp)
target_link_libraries(simulation_model_tests PRIVATE eawr::units eawr::scene)
target_compile_features(simulation_model_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(simulation_model_tests)
add_test(NAME unit_simulation_model_contracts COMMAND simulation_model_tests)
eawr_add_game_data_test(NAME unit_simulation_model_installed_contracts COMMAND simulation_model_tests --installed)

add_executable(model_facts_tests model_facts_tests.cpp unit_tables_fixture.cpp)
target_link_libraries(model_facts_tests PRIVATE eawr::platform_model_facts eawr::units eawr::scene)
target_compile_features(model_facts_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(model_facts_tests)
add_test(NAME unit_model_facts_contracts COMMAND model_facts_tests)
eawr_add_game_data_test(NAME unit_model_facts_installed_contracts COMMAND model_facts_tests --installed)

add_executable(effect_attempts_tests effect_attempts_tests.cpp)
target_link_libraries(effect_attempts_tests PRIVATE eawr::platform_model_facts)
target_compile_features(effect_attempts_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(effect_attempts_tests)
add_test(NAME unit_effect_attempts_contracts COMMAND effect_attempts_tests)

add_executable(galactic_types_tests galactic_types_tests.cpp)
target_link_libraries(galactic_types_tests PRIVATE eawr::units)
target_compile_features(galactic_types_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(galactic_types_tests)
add_test(NAME galactic_type_contracts COMMAND galactic_types_tests)
eawr_add_game_data_test(NAME galactic_type_installed_contracts COMMAND galactic_types_tests --installed)

# Tier labels (cmake/EawrTestTiers.cmake).
eawr_label_tests()

# Left out of the hosted macOS job (docs/macos-testing.md): these skip with exit code 77 where the host has no GameNetworkingSockets,
# installed mod or game data, and the job requires every skip to print its reason in the form "skipped: <reason>".
foreach(eawr_hosted_unavailable_test
    unit_ability_lists_remake
    unit_fleet_remake
    unit_script_named_mod
    unit_space_bodies_mod
    unit_tables_name_index_gc_mod
    unit_tables_name_index_mod
    )
    if(TEST ${eawr_hosted_unavailable_test})
        set_property(TEST ${eawr_hosted_unavailable_test} APPEND PROPERTY LABELS hosted-unavailable)
    endif()
endforeach()

# The data rules and the model rounding against the whole installed game (docs/game-data-rules.md).
add_executable(release_rules_stock_tests release_rules_stock_tests.cpp)
target_include_directories(release_rules_stock_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/units")
target_link_libraries(release_rules_stock_tests PRIVATE eawr::units eawr::scene eawr::assets eawr::data eawr::vfs)
target_compile_features(release_rules_stock_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(release_rules_stock_tests)
eawr_add_game_data_test(NAME release_rules_whole_game_stock COMMAND release_rules_stock_tests)
