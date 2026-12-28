# Python source and synthetic evidence contracts.

add_executable(console_core_tests ../console/core_tests.cpp)
target_link_libraries(console_core_tests PRIVATE eawr::presentation eawr::ui_data)
target_compile_features(console_core_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(console_core_tests)
add_test(NAME console_core_contracts COMMAND console_core_tests)
add_executable(console_battle_tests ../console/battle_tests.cpp)
target_link_libraries(console_battle_tests PRIVATE eawr::presentation eawr::ui_data eawr::sim)
target_compile_features(console_battle_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(console_battle_tests)
add_test(NAME console_battle_transcript COMMAND console_battle_tests
    "${PROJECT_SOURCE_DIR}/tests/console/battle_commands.txt" "${PROJECT_SOURCE_DIR}/tests/console/transcripts/sk_phase1.jsonl")
# DC-5 (#8378): the phase 1 galaxy commands (golden transcript of the envelope bytes, permission, caps, fog, help texts).
add_executable(console_galaxy_tests ../console/galaxy_tests.cpp)
target_link_libraries(console_galaxy_tests PRIVATE eawr::presentation eawr::ui_data eawr::sim eawr::sim_galactic)
target_compile_features(console_galaxy_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(console_galaxy_tests)
add_test(NAME console_galaxy_transcript COMMAND console_galaxy_tests
    "${PROJECT_SOURCE_DIR}/tests/console/galaxy_commands.txt" "${PROJECT_SOURCE_DIR}/tests/console/transcripts/gc_phase1.jsonl")
# #10014: the debug ID viewer gate and id text.
add_executable(console_debug_ids_tests ../console/debug_ids_tests.cpp)
target_link_libraries(console_debug_ids_tests PRIVATE eawr::presentation)
target_compile_features(console_debug_ids_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(console_debug_ids_tests)
add_test(NAME console_debug_ids COMMAND console_debug_ids_tests)
add_executable(console_battle_effect_tests ../console/battle_effect_tests.cpp)
target_link_libraries(console_battle_effect_tests PRIVATE eawr::presentation eawr::ui_data eawr::sim eawr::platform)
target_compile_features(console_battle_effect_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(console_battle_effect_tests)
add_test(NAME console_battle_effects COMMAND console_battle_effect_tests)
# DC-6 viewer attachment (#9035): the console over a battle as the viewer hosts it (permission, offered verbs, order path).
add_executable(console_battle_console_tests ../console/battle_console_tests.cpp)
target_link_libraries(console_battle_console_tests PRIVATE eawr::ui_model eawr::presentation eawr::ui_data eawr::sim)
target_compile_features(console_battle_console_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(console_battle_console_tests)
add_test(NAME console_battle_attachment COMMAND console_battle_console_tests)
# DC-2 (#8371): the console session, key router, Escape gate and history file.
add_executable(console_session_tests ../console/session_tests.cpp)
target_link_libraries(console_session_tests PRIVATE eawr::ui_model eawr::presentation eawr::ui_data)
target_compile_features(console_session_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(console_session_tests)
add_test(NAME console_session_contracts COMMAND console_session_tests)
eawr_add_python_contract(python_console_registry tests.console.test_registry)
add_test(NAME console_transcript COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tests/console/test_transcript.py" "$<TARGET_FILE:sim_headless>")

add_executable(shader_translation_cache_tests shader_translation_cache_tests.cpp)
target_link_libraries(shader_translation_cache_tests PRIVATE eawr::presentation eawr::assets)
target_compile_features(shader_translation_cache_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(shader_translation_cache_tests)
add_test(NAME shader_translation_cache_contracts COMMAND shader_translation_cache_tests)

# Each file runs its CPU contracts; graphical exercises retain their opt-in gates.
add_executable(shader_translation_report_tests shader_translation_report_tests.cpp)
target_link_libraries(shader_translation_report_tests PRIVATE eawr::presentation)
target_compile_features(shader_translation_report_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(shader_translation_report_tests)
add_test(NAME shader_translation_report_contracts COMMAND shader_translation_report_tests)

# --eawr-perf-movers selection (apps/viewer/src/perf_movers.hpp, header only).
add_executable(perf_movers_tests perf_movers_tests.cpp)
target_include_directories(perf_movers_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_compile_features(perf_movers_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(perf_movers_tests)
add_test(NAME perf_movers_contracts COMMAND perf_movers_tests)

# WSH-10/11 healing range art per battle mode (apps/viewer/src/healing_blob_admission.hpp, header only, engine free).
add_executable(healing_blob_admission_tests healing_blob_admission_tests.cpp)
target_include_directories(healing_blob_admission_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_link_libraries(healing_blob_admission_tests PRIVATE eawr::units)
target_compile_features(healing_blob_admission_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(healing_blob_admission_tests)
add_test(NAME healing_blob_admission_contracts COMMAND healing_blob_admission_tests)

# OPC-18 script highlight markers (apps/viewer/src/script_highlights.hpp, header only, engine free).
add_executable(script_highlights_tests script_highlights_tests.cpp)
target_include_directories(script_highlights_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_link_libraries(script_highlights_tests PRIVATE eawr::platform)
target_compile_features(script_highlights_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(script_highlights_tests)
add_test(NAME script_highlights_contracts COMMAND script_highlights_tests)

# BHR-04..06 script radar blips (apps/viewer/src/script_radar_blips.hpp, header only, engine free).
add_executable(script_radar_blips_tests script_radar_blips_tests.cpp)
target_include_directories(script_radar_blips_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_link_libraries(script_radar_blips_tests PRIVATE eawr::platform)
target_compile_features(script_radar_blips_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(script_radar_blips_tests)
add_test(NAME script_radar_blips_contracts COMMAND script_radar_blips_tests)

# Shared decoded UI atlas page (#8579, src/presentation/godot/ui/shared_page_cache.hpp, header only, engine free).
add_executable(shared_page_cache_tests shared_page_cache_tests.cpp)
target_link_libraries(shared_page_cache_tests PRIVATE eawr::assets)
target_include_directories(shared_page_cache_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/presentation/godot")
target_compile_features(shared_page_cache_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(shared_page_cache_tests)
add_test(NAME shared_page_cache_contracts COMMAND shared_page_cache_tests)

# OPC-14 script distance fog switch (apps/viewer/src/script_fog.hpp, header only, engine free).
add_executable(script_fog_tests script_fog_tests.cpp)
target_include_directories(script_fog_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_link_libraries(script_fog_tests PRIVATE eawr::platform)
target_compile_features(script_fog_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(script_fog_tests)
add_test(NAME script_fog_contracts COMMAND script_fog_tests)

eawr_add_python_contract(python_presentation_gpu_expectations tests.presentation.test_gpu_expectations)
add_subdirectory(shader_runtime)


eawr_label_tests()
