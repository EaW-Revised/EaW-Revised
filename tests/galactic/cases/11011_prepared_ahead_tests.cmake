# The campaign prepared ahead of Start: the scheduler, and the installed campaign's equality with the Start path.
eawr_add_test_case(
    NAME galactic_early_preparation_tests
    SOURCES early_preparation_tests.cpp
    TESTS galactic_early_preparation
)
eawr_add_test_case(
    NAME galactic_prepared_ahead_stock_tests
    SOURCES prepared_ahead_stock_tests.cpp
    LIBS eawr::campaign eawr::platform eawr::scene
)
eawr_add_game_data_test(NAME galactic_prepared_ahead_stock COMMAND galactic_prepared_ahead_stock_tests)
set_tests_properties(galactic_prepared_ahead_stock PROPERTIES TIMEOUT 3600 SKIP_REGULAR_EXPRESSION "SKIPPED:")
