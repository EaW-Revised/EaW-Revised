add_executable(data_tests main.cpp retail_values_tests.cpp tag_trace_tests.cpp xml_catalog_tests.cpp xml_inheritance_tests.cpp xml_override_tests.cpp xml_schema_tests.cpp)
find_package(Threads REQUIRED)
target_link_libraries(data_tests PRIVATE eawr::data eawr::vfs Threads::Threads)
target_compile_features(data_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(data_tests)

add_test(NAME data_contracts COMMAND data_tests)

add_executable(record_index_tests record_index_tests.cpp)
target_link_libraries(record_index_tests PRIVATE eawr::data)
target_compile_features(record_index_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(record_index_tests)
add_test(NAME record_index_contracts COMMAND record_index_tests)

# ML-24 (#3631): the stock variants whose blank or TBD values inherit (installed game).
add_executable(xml_installed_ml24_tests xml_installed_ml24_tests.cpp)
target_link_libraries(xml_installed_ml24_tests PRIVATE eawr::data eawr::vfs)
target_compile_features(xml_installed_ml24_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(xml_installed_ml24_tests)
eawr_add_game_data_test(NAME xml_installed_ml24_contracts COMMAND xml_installed_ml24_tests)

add_executable(xml_namespace_tests xml_namespace_tests.cpp)
target_link_libraries(xml_namespace_tests PRIVATE eawr::data)
target_compile_features(xml_namespace_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(xml_namespace_tests)
add_test(NAME xml_namespace_contracts COMMAND xml_namespace_tests)

# The data rules (docs/game-data-rules.md): the rules on invented objects, then on the installed game.
add_executable(game_data_rules_tests game_data_rules_tests.cpp)
target_include_directories(game_data_rules_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/data")
target_link_libraries(game_data_rules_tests PRIVATE eawr::assets eawr::data eawr::vfs)
target_compile_features(game_data_rules_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(game_data_rules_tests)
add_test(NAME game_data_rules_contracts COMMAND game_data_rules_tests contracts)
eawr_add_game_data_test(NAME game_data_rules_stock COMMAND game_data_rules_tests stock)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(
    NAME data_schema_contract_generator
    COMMAND
        "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_schema_contract_generator.py"
        --generator "${PROJECT_SOURCE_DIR}/src/data/generate_schema_contract.py"
        --inventory "${PROJECT_SOURCE_DIR}/plan/inventories/xml-tags.json"
)

# Tier labels (cmake/EawrTestTiers.cmake).
# Each file runs its CPU contracts; graphical exercises retain their opt-in gates.
eawr_add_python_contract(python_data_acceptance_xml_acceptance_evaluator tests.data.acceptance.test_xml_acceptance_evaluator)

add_test(NAME xml_scanner_acceptance_contract
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/acceptance/test_p0_05_acceptance.py"
            --xml-scan "$<TARGET_FILE:xml_scan>")

add_subdirectory(galactic)

eawr_label_tests()

# Load-check attribution (opt-in recorder): zero allocations off, expected phases and counts on.
add_executable(load_profile_tests load_profile_tests.cpp)
target_link_libraries(load_profile_tests PRIVATE eawr::data eawr::vfs)
target_compile_features(load_profile_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(load_profile_tests)
add_test(NAME load_profile_contracts COMMAND load_profile_tests)
