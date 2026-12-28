add_executable(asset_tests main.cpp)
target_link_libraries(asset_tests PRIVATE eawr::assets)
target_compile_features(asset_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(asset_tests)

add_test(NAME asset_contracts COMMAND asset_tests)

add_executable(texture_chain_tests texture_chain_tests.cpp)
target_link_libraries(texture_chain_tests PRIVATE eawr::assets)
target_compile_features(texture_chain_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(texture_chain_tests)
add_test(NAME texture_chain_contracts COMMAND texture_chain_tests)

# legacy #6726: a measurement of the chain step over a mod's textures (skips without EAWR_TEXTURE_TIMING_ROOT).
add_executable(texture_chain_timing texture_chain_timing.cpp)
target_link_libraries(texture_chain_timing PRIVATE eawr::assets)
target_compile_features(texture_chain_timing PRIVATE cxx_std_20)
eawr_target_project_warnings(texture_chain_timing)
add_test(NAME texture_chain_timing COMMAND texture_chain_timing)

add_executable(effect_reader_tests effect_reader_tests.cpp effect_reader_fuzz.cpp effect_inventory.cpp effect_native_probe.cpp)
target_link_libraries(effect_reader_tests PRIVATE eawr::assets)
target_compile_features(effect_reader_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(effect_reader_tests)
add_test(NAME effect_reader_contracts COMMAND effect_reader_tests)

add_executable(effect_version_tests effect_version_tests.cpp)
target_link_libraries(effect_version_tests PRIVATE eawr::assets)
target_compile_features(effect_version_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(effect_version_tests)
add_test(NAME effect_version_contracts COMMAND effect_version_tests)

add_executable(map_tests map_decode_tests.cpp map_reference_tests.cpp map_rules_tests.cpp map_tests.cpp)
target_link_libraries(map_tests PRIVATE eawr::assets)
target_compile_features(map_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(map_tests)
add_test(NAME map_contracts COMMAND map_tests)

add_executable(mtd_tests mtd_tests.cpp)
target_link_libraries(mtd_tests PRIVATE eawr::assets)
target_compile_features(mtd_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(mtd_tests)

add_test(NAME mtd_contracts COMMAND mtd_tests)

add_executable(mod_atlas_tests mod_atlas_tests.cpp)
target_link_libraries(mod_atlas_tests PRIVATE eawr::assets eawr::ui_model)
target_compile_features(mod_atlas_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(mod_atlas_tests)
add_test(NAME mod_atlas_contracts COMMAND mod_atlas_tests)

add_executable(name_resolution_table_tests name_resolution_table_tests.cpp)
target_link_libraries(name_resolution_table_tests PRIVATE eawr::assets)
target_compile_features(name_resolution_table_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(name_resolution_table_tests)
add_test(NAME name_resolution_table COMMAND name_resolution_table_tests)

add_executable(asset_degrade_tests asset_degrade_tests.cpp)
target_link_libraries(asset_degrade_tests PRIVATE eawr::assets eawr::presentation)
target_include_directories(asset_degrade_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_compile_features(asset_degrade_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(asset_degrade_tests)
add_test(NAME asset_degrade_contracts COMMAND asset_degrade_tests)

add_executable(loading_name_resolution_tests loading_name_resolution_tests.cpp)
target_link_libraries(loading_name_resolution_tests PRIVATE eawr::assets)
target_include_directories(loading_name_resolution_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_compile_features(loading_name_resolution_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(loading_name_resolution_tests)
add_test(NAME loading_name_resolution COMMAND loading_name_resolution_tests)

find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
add_test(
    NAME asset_validate_report_contracts
    COMMAND
        "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_asset_validate.py"
        "--validator" "$<TARGET_FILE:asset_validate>"
)
add_test(
    NAME mtd_inventory_contracts
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_mtd_inventory.py"
)
add_test(
    NAME map_reference_map_pins
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_map_reference_maps.py"
)
add_test(
    NAME sky_scan_report_contracts
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_sky_scan.py" "--scanner" "$<TARGET_FILE:sky_scan>"
)

# Tier labels (cmake/EawrTestTiers.cmake).
eawr_label_tests()
