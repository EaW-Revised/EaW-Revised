add_executable(scene_tests scene_asset_state_tests.cpp scene_build_tests.cpp scene_issue_tests.cpp scene_tests.cpp)
target_link_libraries(scene_tests PRIVATE eawr::scene eawr::platform eawr::presentation)
target_compile_features(scene_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(scene_tests)
add_test(NAME scene_contracts COMMAND scene_tests)

add_executable(model_cache_budget_tests model_cache_budget_tests.cpp)
target_include_directories(model_cache_budget_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_compile_features(model_cache_budget_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(model_cache_budget_tests)
add_test(NAME model_cache_budget_contracts COMMAND model_cache_budget_tests)

add_executable(compose_texture_cache_tests compose_texture_cache_tests.cpp)
target_link_libraries(compose_texture_cache_tests PRIVATE eawr::scene)
target_include_directories(compose_texture_cache_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/apps/viewer/src"
    "${PROJECT_SOURCE_DIR}/src/presentation/godot")
target_compile_features(compose_texture_cache_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(compose_texture_cache_tests)
add_test(NAME compose_texture_cache_contracts COMMAND compose_texture_cache_tests)

# What the live units' emitter preparation reads of a population, and when it runs beside the compose.
add_executable(emitter_asset_inputs_tests emitter_asset_inputs_tests.cpp)
target_link_libraries(emitter_asset_inputs_tests PRIVATE eawr::scene)
target_include_directories(emitter_asset_inputs_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_compile_features(emitter_asset_inputs_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(emitter_asset_inputs_tests)
add_test(NAME emitter_asset_inputs_contracts COMMAND emitter_asset_inputs_tests)

# legacy #6726: the galaxy scene's load-time mip chain policy.
add_executable(galactic_texture_chain_tests galactic_texture_chain_tests.cpp)
target_link_libraries(galactic_texture_chain_tests PRIVATE eawr::scene)
target_include_directories(galactic_texture_chain_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/apps/viewer/src"
    "${PROJECT_SOURCE_DIR}/src/presentation/godot")
target_compile_features(galactic_texture_chain_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(galactic_texture_chain_tests)
add_test(NAME galactic_texture_chain_contracts COMMAND galactic_texture_chain_tests)

# #6771 row 4: the galaxy view's texture names resolve through the shared resolver.
add_executable(galactic_texture_name_tests galactic_texture_name_tests.cpp)
target_link_libraries(galactic_texture_name_tests PRIVATE eawr::assets)
target_include_directories(galactic_texture_name_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_compile_features(galactic_texture_name_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(galactic_texture_name_tests)
add_test(NAME galactic_texture_name_contracts COMMAND galactic_texture_name_tests)

add_executable(space_population_tests space_population_tests.cpp)
target_link_libraries(space_population_tests PRIVATE eawr::scene)
target_compile_features(space_population_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(space_population_tests)
add_test(NAME space_population_contracts COMMAND space_population_tests)

add_executable(shader_routes_tests shader_routes_tests.cpp)
target_link_libraries(shader_routes_tests PRIVATE eawr::scene)
target_compile_features(shader_routes_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(shader_routes_tests)
add_test(NAME shader_routes_contracts COMMAND shader_routes_tests)

# BML-05, BML-06: the groups of merged props and the order their see-through parts are drawn in.
add_executable(merge_order_tests merge_order_tests.cpp)
target_include_directories(merge_order_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/presentation/godot")
target_link_libraries(merge_order_tests PRIVATE eawr::scene)
target_compile_features(merge_order_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(merge_order_tests)
add_test(NAME merge_order_contracts COMMAND merge_order_tests)

# The standing shader-route gate for installed mods: the unhandled (mod, shader) pairs equal the baseline (skips off a mod host).
add_executable(shader_route_corpus_tests shader_route_corpus_tests.cpp)
target_link_libraries(shader_route_corpus_tests PRIVATE eawr::scene eawr::mods)
target_compile_features(shader_route_corpus_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(shader_route_corpus_tests)
eawr_add_game_data_test(NAME shader_route_corpus_game_data
    COMMAND shader_route_corpus_tests "${CMAKE_CURRENT_SOURCE_DIR}/shader_route_baseline.txt")
# Opt-in per-mod route census (#3824 step 1): prints per-use counts; fails on mount errors or an explicitly requested drift check.
eawr_add_game_data_test(NAME shader_route_census_game_data
    COMMAND shader_route_corpus_tests "${CMAKE_CURRENT_SOURCE_DIR}/shader_route_baseline.txt" --census)

add_executable(idle_tags_tests idle_tags_tests.cpp)
target_link_libraries(idle_tags_tests PRIVATE eawr::scene)
target_compile_features(idle_tags_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(idle_tags_tests)
add_test(NAME idle_tags_contracts COMMAND idle_tags_tests)

find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
add_test(
    NAME scene_inventory_contracts
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_scene_inventory.py"
        --scanner "$<TARGET_FILE:scene_scan>"
)
# The committed inventories against a fresh scan of the installed game, one test per view so they run side by side.
foreach(profile IN ITEMS eaw foc)
    eawr_add_game_data_test(NAME scene_inventory_drift_${profile}_game_data
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_scene_inventory.py"
            --scanner "$<TARGET_FILE:scene_scan>" --installed ${profile})
endforeach()

add_executable(scene_evidence_producer scene_evidence.cpp)
target_link_libraries(scene_evidence_producer PRIVATE eawr::scene eawr::platform)
target_compile_features(scene_evidence_producer PRIVATE cxx_std_20)
eawr_target_project_warnings(scene_evidence_producer)

set(EAWR_SCENE_FIXTURE "${PROJECT_SOURCE_DIR}/tests/assets/fixtures/scene_fixture.py")
set(EAWR_SCENE_EVIDENCE_DIR "${CMAKE_BINARY_DIR}/scene-evidence")
add_custom_target(scene_evidence
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/produce_scene_evidence.py"
        --program "$<TARGET_FILE:scene_evidence_producer>"
        --fixture "${EAWR_SCENE_FIXTURE}"
        --output "${EAWR_SCENE_EVIDENCE_DIR}"
    DEPENDS scene_evidence_producer
    VERBATIM
)

add_test(NAME scene_evidence_contracts
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/produce_scene_evidence.py"
        --program "$<TARGET_FILE:scene_evidence_producer>"
        --fixture "${EAWR_SCENE_FIXTURE}"
        --output "${CMAKE_BINARY_DIR}/scene-evidence-test"
        --target local-test
        --build-id 0000000000000000000000000000000000000000
        --self-test
)
add_test(NAME scene_evidence_comparator_contracts
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover
        -s "${CMAKE_CURRENT_SOURCE_DIR}" -p test_compare_scene_evidence.py
)
set_tests_properties(scene_evidence_comparator_contracts PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")

# Tier labels (cmake/EawrTestTiers.cmake).
eawr_label_tests()

add_executable(model_sha_reuse_tests model_sha_reuse_tests.cpp)
target_link_libraries(model_sha_reuse_tests PRIVATE eawr::scene)
target_compile_features(model_sha_reuse_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(model_sha_reuse_tests)
add_test(NAME model_sha_reuse_contracts COMMAND model_sha_reuse_tests)

add_executable(ordered_model_ahead_tests ordered_model_ahead_tests.cpp)
target_link_libraries(ordered_model_ahead_tests PRIVATE eawr::scene)
target_compile_features(ordered_model_ahead_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ordered_model_ahead_tests)
add_test(NAME ordered_model_ahead_contracts COMMAND ordered_model_ahead_tests)

add_executable(texture_prefetch_tests texture_prefetch_tests.cpp)
target_link_libraries(texture_prefetch_tests PRIVATE eawr::scene)
target_compile_features(texture_prefetch_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(texture_prefetch_tests)
add_test(NAME texture_prefetch_contracts COMMAND texture_prefetch_tests)

add_executable(particle_texture_load_tests particle_texture_load_tests.cpp)
target_link_libraries(particle_texture_load_tests PRIVATE eawr::scene)
target_include_directories(particle_texture_load_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/apps/viewer/src"
    "${PROJECT_SOURCE_DIR}/src/presentation/godot")
target_compile_features(particle_texture_load_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(particle_texture_load_tests)
add_test(NAME particle_texture_load_contracts COMMAND particle_texture_load_tests)
