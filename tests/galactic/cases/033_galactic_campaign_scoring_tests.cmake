eawr_add_test_case(
    NAME galactic_campaign_scoring_tests
    SOURCES campaign_scoring_tests.cpp
    LIBS eawr::campaign eawr::platform eawr::data eawr::vfs
    TESTS galactic_campaign_scoring_contracts
)

eawr_add_game_data_test(NAME galactic_campaign_scoring_stock COMMAND galactic_campaign_scoring_tests --installed)
eawr_add_game_data_test(NAME galactic_campaign_scoring_stock_live
    COMMAND galactic_campaign_scoring_tests --installed-live stock Sandbox_Equal_Footing_Rebel TEXT_REBEL_TITLE)
set_tests_properties(galactic_campaign_scoring_stock galactic_campaign_scoring_stock_live PROPERTIES LABELS game-data)
set_tests_properties(galactic_campaign_scoring_stock_live PROPERTIES TIMEOUT 1800)
# Installed mods' own scoring scripts at the end of a campaign with builds: one answers with random numbers, one counts
# (its military value for four builds and one loss of a type is 1 - 1/5).
eawr_add_game_data_test(NAME galactic_campaign_scoring_mod_random COMMAND galactic_campaign_scoring_tests --installed-mod 1397421866)
eawr_add_game_data_test(NAME galactic_campaign_scoring_mod_counted COMMAND galactic_campaign_scoring_tests --installed-mod 1125571106 0.8)
# The end screen of a running campaign: the resident scoring script answers. The first mod builds its title from the campaign's
# GlobalValues and live objects, the second from its scores.
eawr_add_game_data_test(NAME galactic_campaign_scoring_mod_live_values
    COMMAND galactic_campaign_scoring_tests --installed-live 1125571106 IsardsRevenge_Rebel "Rank ")
eawr_add_game_data_test(NAME galactic_campaign_scoring_mod_live_random
    COMMAND galactic_campaign_scoring_tests --installed-live 1397421866 Sandbox_Tutorial_Rebel)
set_tests_properties(galactic_campaign_scoring_mod_random galactic_campaign_scoring_mod_counted
    galactic_campaign_scoring_mod_live_values galactic_campaign_scoring_mod_live_random PROPERTIES
    LABELS "game-data;mod-data" TIMEOUT 1800)
