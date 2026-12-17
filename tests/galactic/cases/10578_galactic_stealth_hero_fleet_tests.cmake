eawr_add_galactic_area_case(
    AREA galactic_area_live_campaign
    NO_ARGS

    NAME galactic_stealth_hero_fleet_tests
    SOURCES stealth_hero_fleet_tests.cpp
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/apps/viewer/src"
    LIBS eawr::campaign eawr::platform eawr::presentation
    TESTS galactic_stealth_hero_fleet
)
