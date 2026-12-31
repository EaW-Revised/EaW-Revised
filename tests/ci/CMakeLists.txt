find_package(Python3 REQUIRED COMPONENTS Interpreter)
if(MSVC)
    set(symbol_checks --without-symbols "$<TARGET_FILE:tests>")
    foreach(target IN LISTS EAWR_SYMBOL_TARGETS)
        list(APPEND symbol_checks
            "$<IF:$<BOOL:${EAWR_DEBUG_SYMBOLS}>,--with-symbols,--without-symbols>"
            "$<TARGET_FILE:${target}>")
    endforeach()
    add_test(NAME ci_windows_symbol_scope COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/check_windows_symbol_scope.py" ${symbol_checks})
endif()
add_test(NAME ci_python_helpers COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_python_helpers.py")
add_test(NAME ci_tool_facades COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_tool_facades.py")

# Public documentation describes work; tracker numbers are explicit legacy references.
add_test(NAME ci_doc_refs COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/publish_scan/doc_refs.py"
         --root "${PROJECT_SOURCE_DIR}")
add_test(NAME ci_doc_refs_contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_doc_refs.py")
# The replay number registry (docs/registries/replay-numbers.json): doc, registry and code constants agree.
add_test(NAME ci_replay_numbers COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/check_replay_numbers.py"
         --root "${PROJECT_SOURCE_DIR}")
add_test(NAME ci_replay_numbers_contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_replay_numbers.py")




add_test(NAME ci_native_cpp_fixture COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_native_cpp_fixture.py")
add_test(NAME ci_game_data_tests COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_game_data_tests.py")

# The XML tag registry gate (docs/tag-coverage.md): every (class, tag) of the FoC XML has a row with what its status
# needs, every applied code location exists, the JSON and its rendering are canonical. Without game data; the
# game-data half (tag_registry_game_data) sits with the inventory tests.
add_test(
    NAME ci_tag_registry
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/inventory/tag_registry.py" check
            --repo "${PROJECT_SOURCE_DIR}"
)
add_test(NAME ci_tag_registry_no_targets COMMAND "${Python3_EXECUTABLE}"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_tag_registry_no_targets.py")
# Every sound tag of the data names what starts it in a space and in a land battle (docs/tag-coverage.md, sound routes).
add_test(NAME ci_sound_routes COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_sound_routes.py")
set_tests_properties(ci_sound_routes PROPERTIES LABELS "ci-tools")

# The XML literal gate (docs/tag-coverage.md): source code must not name a FoC XML tag next to a numeric literal, except
# a documented `xml-fallback:` default or an entry of config/xml-literal-allowlist.json (which may only shrink).
add_test(
    NAME ci_xml_literal_gate
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/inventory/xml_literal_check.py" check
            --repo "${PROJECT_SOURCE_DIR}" --base-ref origin/main
)
set_tests_properties(ci_xml_literal_gate PROPERTIES LABELS "ci-tools")
add_test(NAME ci_xml_literal_check COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_xml_literal_check.py")
set_tests_properties(ci_xml_literal_check PROPERTIES LABELS "ci-tools")
add_test(NAME ci_value_leniency_scan COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_value_leniency_scan.py")
set_tests_properties(ci_value_leniency_scan PROPERTIES LABELS "ci-tools")
add_test(NAME ci_game_constant_kinds COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_game_constant_kinds.py")
set_tests_properties(ci_game_constant_kinds PROPERTIES LABELS "ci-tools")

# The MSVC shift-guard probe (cmake/EawrMsvcGuard.cmake, legacy #3930).
add_test(
    NAME ci_msvc_guard
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_msvc_guard.py"
)
set_property(TEST ci_msvc_guard APPEND PROPERTY LABELS needs-compiler)

# #527: the shared evidence-read retry guard, and that every tools/compare_*.py comparator uses it.
add_test(
    NAME ci_evidence_io
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_evidence_io.py"
)

# Linux x64 player fresh-user gate: verdict parser, zip modes, evidence shape.


# #825: no FoC engine class/method names in tracked files (tools/cleanroom_check.py).
add_test(
    NAME ci_cleanroom_check
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_cleanroom_check.py"
)

# The publish scan the public tree must pass (tools/publish_scan; the public CI runs it over the tree).
add_test(
    NAME ci_publish_scan
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_publish_scan.py"
)

# The asset-name guard: new hand-rolled texture/model name resolution fails, the allowlist only shrinks.


# ML-02: every viewer mode mounts a mod's whole folder chain, never one hand-made mod layer.
add_test(NAME ci_mod_root_chain
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_mod_root_chain.py")

# The degradation gate (tools/ci/degradation_gate.py): a count that rises or a new class fails, one that falls is an
# improvement, --update is deterministic, malformed input is refused.


# The source gates run by every cross job (tools/offload/cross_source_gates.py): one reused work tree, one run at a time behind a
# lock, a corrupted tree is recreated, the receipt and the baseline comparison are unchanged.


# The mod degradation sweep (tools/ci/degradation_sweep.py) with a stand-in sim_headless: targets are deleted before the runs,
# the gate gets --expect-all and --since, the matrix and the baseline stay in step.


# The release packager (tools/release, docs/releasing.md) on a stand-in build tree.


# About 1,030 s on a full Windows run (config/test-durations.json); it once sat idle for two hours (#9457). CTest's own limit of
# 1500 s (include(CTest)) leaves a slow host little room.



add_test(
    NAME ci_release_builds
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_release_builds.py"
)
add_test(
    NAME ci_upload_release
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_upload_release.py"
)
add_test(
    NAME ci_linux_appimage_recovery
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_linux_appimage_recovery.py"
)
add_test(
    NAME ci_macos_app
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_macos_app.py"
)
add_test(
    NAME ci_publish_kit
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_publish_kit.py"
)
add_test(
    NAME ci_release_version
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_release_version.py"
)
set_tests_properties(ci_release_version PROPERTIES ENVIRONMENT "EAWR_CMAKE_COMMAND=${CMAKE_COMMAND}")
# Configures with CMake's default generator, whose build tool a Windows host without a compiler does not have (#13318).
set_property(TEST ci_release_version APPEND PROPERTY LABELS needs-compiler)

# Contracts added by the melee, menu, minimap and galactic HUD work.
eawr_add_python_contract(python_performance_melee_parity_analyze tests.performance.test_melee_parity_analyze)
eawr_add_python_contract(python_performance_melee_staging tests.performance.test_melee_staging)
eawr_add_python_contract(python_presentation_renderer_menu_mod_layouts tests.presentation.renderer.test_menu_mod_layouts)

eawr_add_python_contract(python_presentation_renderer_viewer_galactic_fleet_stack_popup_runtime tests.presentation.renderer.test_viewer_galactic_fleet_stack_popup_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_galactic_unknown_units_runtime tests.presentation.renderer.test_viewer_galactic_unknown_units_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_galactic_transit_fleet_card_runtime tests.presentation.renderer.test_viewer_galactic_transit_fleet_card_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_galactic_planet_tooltips_runtime tests.presentation.renderer.test_viewer_galactic_planet_tooltips_runtime)

eawr_add_python_contract(python_presentation_renderer_viewer_galactic_orbit_runtime tests.presentation.renderer.test_viewer_galactic_orbit_runtime)

eawr_add_python_contract(python_performance_audio_loop_stream_cache tests.performance.test_audio_loop_stream_cache)





eawr_add_python_contract(python_performance_remake_bench tests.performance.test_remake_bench)
eawr_add_python_contract(python_performance_drawtype_profile tests.performance.test_drawtype_profile)
eawr_add_python_contract(python_performance_hull_drill tests.performance.test_hull_drill)
eawr_add_python_contract(python_performance_load_frame_watchdog tests.performance.test_load_frame_watchdog)
eawr_add_python_contract(python_performance_gc_quality tests.performance.test_gc_quality)
eawr_add_python_contract(python_performance_perf_capture_summary tests.performance.test_perf_capture_summary)







eawr_add_python_contract(python_presentation_renderer_land_viewport tests.presentation.renderer.test_land_viewport)

eawr_add_python_contract(python_presentation_renderer_viewer_galactic_ground_stack_runtime tests.presentation.renderer.test_viewer_galactic_ground_stack_runtime)

eawr_add_python_contract(python_presentation_renderer_viewer_galactic_ground_slots_eye tests.presentation.renderer.test_viewer_galactic_ground_slots_eye)
eawr_add_python_contract(python_presentation_renderer_viewer_galactic_pause_runtime tests.presentation.renderer.test_viewer_galactic_pause_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_galactic_pause_banner_runtime tests.presentation.renderer.test_viewer_galactic_pause_banner_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_galactic_paused_reveal_runtime tests.presentation.renderer.test_viewer_galactic_paused_reveal_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_galactic_pan_runtime tests.presentation.renderer.test_viewer_galactic_pan_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_galactic_right_click_order_runtime tests.presentation.renderer.test_viewer_galactic_right_click_order_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_galactic_lan_door_runtime tests.presentation.renderer.test_viewer_galactic_lan_door_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_galactic_lan_roster_runtime tests.presentation.renderer.test_viewer_galactic_lan_roster_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_galactic_tour_runtime tests.presentation.renderer.test_viewer_galactic_tour_runtime)

# Tier labels (cmake/EawrTestTiers.cmake).
add_test(NAME ci_campaign_policy_compare COMMAND "${Python3_EXECUTABLE}"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_campaign_policy_compare.py")



add_test(NAME ci_kit_engine COMMAND "${Python3_EXECUTABLE}"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_kit_engine.py")
add_test(NAME ci_engine_signature_pins COMMAND "${Python3_EXECUTABLE}"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_engine_signature_pins.py")









add_test(NAME ci_viewer_float_contraction COMMAND "${Python3_EXECUTABLE}"
         "${CMAKE_CURRENT_SOURCE_DIR}/test_viewer_float_contraction.py")

eawr_add_python_contract(python_presentation_renderer_viewer_galactic_surface_pickup_live_runtime tests.presentation.renderer.test_viewer_galactic_surface_pickup_live_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_stealth_move_runtime tests.presentation.renderer.test_viewer_stealth_move_runtime)


eawr_add_python_contract(python_presentation_renderer_viewer_galactic_probe_live_runtime tests.presentation.renderer.test_viewer_galactic_probe_live_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_galactic_wheel_zoom_runtime tests.presentation.renderer.test_viewer_galactic_wheel_zoom_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_story_summary_runtime tests.presentation.renderer.test_viewer_story_summary_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_story_summary_remake_runtime tests.presentation.renderer.test_viewer_story_summary_remake_runtime)
eawr_add_python_contract(python_presentation_renderer_viewer_story_letterbox_runtime tests.presentation.renderer.test_viewer_story_letterbox_runtime)

eawr_label_tests(DEFAULT ci-tools)


