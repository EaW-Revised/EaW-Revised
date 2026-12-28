# The mod core (src/mods) against synthetic fixture trees built in a temporary folder; no game data.
add_executable(mods_tests mods_tests.cpp chain_tests.cpp)
target_link_libraries(mods_tests PRIVATE eawr::mods)
target_compile_features(mods_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(mods_tests)

add_test(NAME mods_contracts COMMAND mods_tests)

add_executable(mods_save_description_tests save_description_tests.cpp)
target_link_libraries(mods_save_description_tests PRIVATE eawr::mods)
target_compile_features(mods_save_description_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(mods_save_description_tests)
add_test(NAME mods_save_description_contracts COMMAND mods_save_description_tests)

add_executable(mods_profile_tests profile_tests.cpp)
target_link_libraries(mods_profile_tests PRIVATE eawr::mods)
target_compile_features(mods_profile_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(mods_profile_tests)
add_test(NAME mods_profile_contracts COMMAND mods_profile_tests)
add_test(NAME mods_profile_symlink COMMAND mods_profile_tests --symlink-only)
set_tests_properties(mods_profile_symlink PROPERTIES SKIP_RETURN_CODE 77)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME mods_profile_cli COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/test_profile_cli.py" "$<TARGET_FILE:sim_headless>")

# Tier labels (cmake/EawrTestTiers.cmake).
add_executable(mods_file_index_tests file_index_tests.cpp)
target_link_libraries(mods_file_index_tests PRIVATE eawr::mods eawr::vfs)
eawr_target_project_warnings(mods_file_index_tests)
add_test(NAME mods_file_index_contracts COMMAND mods_file_index_tests)

add_executable(mods_conflicts_tests conflicts_tests.cpp)
target_link_libraries(mods_conflicts_tests PRIVATE eawr::mods eawr::vfs)
eawr_target_project_warnings(mods_conflicts_tests)
add_test(NAME mods_conflicts_contracts COMMAND mods_conflicts_tests)

add_executable(mods_shader_translation_tests shader_translation_tests.cpp)
target_link_libraries(mods_shader_translation_tests PRIVATE eawr::mods)
target_compile_features(mods_shader_translation_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(mods_shader_translation_tests)
add_test(NAME mods_shader_translation_contracts COMMAND mods_shader_translation_tests)

add_executable(mods_content_digest_tests content_digest_tests.cpp)
target_link_libraries(mods_content_digest_tests PRIVATE eawr::mods)
target_compile_features(mods_content_digest_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(mods_content_digest_tests)
target_compile_definitions(mods_content_digest_tests PRIVATE EAWR_CONTENT_DIGEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}")
add_test(NAME mods_content_digest_contracts COMMAND mods_content_digest_tests)
add_test(NAME mods_content_digest_vector COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/content_digest_vector.py" "${CMAKE_CURRENT_SOURCE_DIR}/content_digest_tests.cpp")
add_test(NAME mods_content_digest_startup COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_digest_startup.py")
# The only limit on the test's waits (#9284): 110 s on a busy Windows host.
set_tests_properties(mods_content_digest_contracts PROPERTIES TIMEOUT 600)
set_tests_properties(mods_content_digest_vector PROPERTIES SKIP_RETURN_CODE 77)

# Measurement tool, not part of the normal build: cmake --build <dir> --target mods_content_digest_tool
# then: mods_content_digest_tool <mod folder> [cache folder] (reads the folder, writes only the cache folder).
add_executable(mods_content_digest_tool EXCLUDE_FROM_ALL content_digest_tool.cpp)
target_link_libraries(mods_content_digest_tool PRIVATE eawr::mods)
target_compile_features(mods_content_digest_tool PRIVATE cxx_std_20)
eawr_target_project_warnings(mods_content_digest_tool)

eawr_label_tests()

# The running window's icon chooser (owner request 12-02, presentation only): the pick inside a folder, the mod chain
# order and the Revised fallback.
add_executable(mods_window_icon_tests window_icon_tests.cpp)
target_link_libraries(mods_window_icon_tests PRIVATE eawr::mods)
target_compile_features(mods_window_icon_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(mods_window_icon_tests)
add_test(NAME mods_window_icon_contracts COMMAND mods_window_icon_tests)

# The folders of the Steam, GOG and disc editions.
add_executable(mods_game_layout_tests game_layout_tests.cpp)
target_link_libraries(mods_game_layout_tests PRIVATE eawr::mods)
target_compile_features(mods_game_layout_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(mods_game_layout_tests)
add_test(NAME mods_game_layout_contracts COMMAND mods_game_layout_tests)
