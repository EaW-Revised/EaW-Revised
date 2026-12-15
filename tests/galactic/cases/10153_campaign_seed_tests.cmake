# #10153: a new campaign draws a seed; every load route and a replay keep it.
eawr_add_test_case(
    NAME galactic_campaign_seed_stock_tests
    SOURCES campaign_seed_stock_tests.cpp
    LIBS eawr::campaign eawr::checkpoint eawr::platform eawr::net
)
eawr_add_game_data_test(NAME galactic_campaign_seed_stock COMMAND galactic_campaign_seed_stock_tests)
set_tests_properties(galactic_campaign_seed_stock PROPERTIES TIMEOUT 3600 SKIP_REGULAR_EXPRESSION "SKIPPED:")
