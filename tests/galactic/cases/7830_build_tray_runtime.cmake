eawr_add_python_contract(python_presentation_renderer_galactic_build_tray_runtime
    tests.presentation.renderer.test_viewer_galactic_build_tray_runtime)
set_tests_properties(python_presentation_renderer_galactic_build_tray_runtime PROPERTIES LABELS gpu)
# #10058: the open tray's back scrolls with the bar's MeshAlphaScroll art (AOTCW, needs its Workshop mod; skips without it).
eawr_add_python_contract(python_presentation_renderer_galactic_build_tray_scroll_runtime
    tests.presentation.renderer.test_viewer_galactic_build_tray_scroll_runtime)
set_tests_properties(python_presentation_renderer_galactic_build_tray_scroll_runtime PROPERTIES LABELS gpu)
# GBT-18, GBT-28: what rides on the replacing tray, on two Workshop mods with controls above their bar (skips without them).
eawr_add_python_contract(python_presentation_renderer_galactic_build_tray_riding_runtime
    tests.presentation.renderer.test_viewer_galactic_build_tray_riding_runtime)
set_tests_properties(python_presentation_renderer_galactic_build_tray_riding_runtime PROPERTIES LABELS gpu)
# GBT-07: the tray key's refusal set covers every key the galaxy view handles (source scan, no engine).
add_test(NAME galactic_build_tray_key_pin
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/galactic/test_build_tray_key_pin.py")
eawr_add_python_contract(python_presentation_renderer_galactic_added_button_states_runtime
    tests.presentation.renderer.test_viewer_galactic_added_button_states_runtime)
set_tests_properties(python_presentation_renderer_galactic_added_button_states_runtime PROPERTIES LABELS gpu)
