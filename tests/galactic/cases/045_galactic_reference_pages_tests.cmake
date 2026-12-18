eawr_add_test_case(
    NAME galactic_reference_pages_tests
    SOURCES reference_pages_tests.cpp
        "${PROJECT_SOURCE_DIR}/apps/viewer/src/galactic/reference_catalog.cpp"
        "${PROJECT_SOURCE_DIR}/apps/viewer/src/galactic/reference_pages.cpp"
        "${PROJECT_SOURCE_DIR}/apps/viewer/src/galactic/reference_publication.cpp"
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/apps/viewer/src"
    LIBS eawr::sim_galactic eawr::data eawr::vfs eawr::ui_data
    TESTS galactic_reference_pages_contracts
)

eawr_add_python_contract(python_presentation_renderer_galactic_reference_pages_runtime
    tests.presentation.renderer.test_viewer_galactic_reference_pages_runtime)
set_tests_properties(python_presentation_renderer_galactic_reference_pages_runtime PROPERTIES LABELS gpu)
# Legacy #7265: the first droid hint reaches the advisor line and the Droid Log page.
eawr_add_python_contract(python_presentation_renderer_galactic_advisor_hints_runtime
    tests.presentation.renderer.test_viewer_galactic_advisor_hints_runtime)
set_tests_properties(python_presentation_renderer_galactic_advisor_hints_runtime PROPERTIES LABELS gpu)
# Legacy #10766: the help and story-arc buttons beside the clock answer on their drawn art (stock and Remake).
eawr_add_python_contract(python_presentation_renderer_galactic_time_panel_hit_runtime
    tests.presentation.renderer.test_viewer_galactic_time_panel_hit_runtime)
set_tests_properties(python_presentation_renderer_galactic_time_panel_hit_runtime PROPERTIES LABELS gpu)
