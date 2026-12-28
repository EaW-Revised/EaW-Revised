add_executable(vfs_tests main.cpp)
# The worker-thread read contract (L1.2) runs on std::thread.
find_package(Threads REQUIRED)
target_link_libraries(vfs_tests PRIVATE eawr::vfs Threads::Threads)
target_compile_features(vfs_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(vfs_tests)

add_test(NAME vfs_contracts COMMAND vfs_tests)

add_executable(vfs_patch_tests patch_tests.cpp)
target_link_libraries(vfs_patch_tests PRIVATE eawr::vfs)
target_compile_features(vfs_patch_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(vfs_patch_tests)
add_test(NAME vfs_submod_patches COMMAND vfs_patch_tests)

# A 2007 installation with Steam's patch archives; skips unless EAWR_EAW_GAME_ROOT and EAWR_2007_GAME_ROOT are both set.
add_executable(edition_data_tests edition_data_tests.cpp)
target_link_libraries(edition_data_tests PRIVATE eawr::vfs)
target_compile_features(edition_data_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(edition_data_tests)
add_test(NAME edition_data_stock COMMAND edition_data_tests)
set_tests_properties(edition_data_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:")

find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
add_test(
    NAME vfs_supplemental
    COMMAND
        "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/acceptance/run_supplemental.py"
        --repo-root "${PROJECT_SOURCE_DIR}"
        --asset-scan "$<TARGET_FILE:asset_scan>"
        --vfs-tests "$<TARGET_FILE:vfs_tests>"
        --synthetic-only
)
add_test(
    NAME asset_io_boundary
    COMMAND
        "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_asset_io_boundary.py"
        --root "${PROJECT_SOURCE_DIR}"
)

# Tier labels (cmake/EawrTestTiers.cmake).
eawr_label_tests()
