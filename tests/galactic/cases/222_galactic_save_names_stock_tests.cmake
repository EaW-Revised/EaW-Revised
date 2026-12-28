# The name record of an installed campaign's save (optional section 0x8005) against the numbers that campaign really uses.
eawr_add_test_case(
    NAME galactic_save_names_stock_tests
    SOURCES save_names_stock_tests.cpp
    LIBS eawr::campaign eawr::checkpoint eawr::platform
)
eawr_add_game_data_test(NAME galactic_save_names_stock COMMAND galactic_save_names_stock_tests)
set_tests_properties(galactic_save_names_stock PROPERTIES TIMEOUT 1200 SKIP_REGULAR_EXPRESSION "SKIPPED:")
