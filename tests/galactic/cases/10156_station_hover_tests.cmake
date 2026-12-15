eawr_add_test_case(
    NAME galactic_station_hover_tests
    SOURCES station_hover_tests.cpp
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/apps/viewer/src"
    LIBS eawr::sim_galactic eawr::platform eawr::ui_model
    TESTS galactic_station_hover
)
