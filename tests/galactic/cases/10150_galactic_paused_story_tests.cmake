eawr_add_galactic_area_case(
    AREA galactic_area_story_filters

    NAME galactic_paused_story_tests
    SOURCES paused_story_tests.cpp
    # The same links and includes as every case of this area.
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/apps/viewer/src"
    LIBS eawr::campaign eawr::platform eawr::checkpoint eawr::sim_galactic eawr::ui_data
)

add_test(NAME galactic_paused_story_contracts COMMAND galactic_area_story_filters galactic_paused_story_tests "${CMAKE_CURRENT_BINARY_DIR}/paused-story")

# #10260: a snapshot member that display_change_since misses would never be redrawn under a pause.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME galactic_snapshot_display_columns
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/snapshot_display_columns_check.py" "${PROJECT_SOURCE_DIR}")
