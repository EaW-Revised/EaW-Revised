eawr_add_galactic_area_case(
    AREA galactic_area_tactical_return

    NAME galactic_tactical_return_tests
    SOURCES tactical_return_tests.cpp
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/src/script/foc"
    LIBS eawr::script_foc eawr::campaign eawr::checkpoint eawr::platform
    TESTS galactic_tactical_return
)

eawr_add_game_data_test(NAME galactic_tactical_return_stock COMMAND galactic_area_tactical_return galactic_tactical_return_tests --installed)
set_tests_properties(galactic_tactical_return_stock PROPERTIES LABELS game-data)
