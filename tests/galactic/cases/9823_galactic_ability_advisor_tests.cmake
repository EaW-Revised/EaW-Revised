eawr_add_test_case(
    NAME galactic_ability_advisor_tests
    SOURCES ability_advisor_tests.cpp
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/apps/viewer/src" "${PROJECT_SOURCE_DIR}/tests/ui"
    LIBS eawr::sim_galactic eawr::ui_data
    TESTS galactic_ability_advisor
)

set_tests_properties(galactic_ability_advisor PROPERTIES LABELS "game-data" SKIP_REGULAR_EXPRESSION "corpus: skipped")
