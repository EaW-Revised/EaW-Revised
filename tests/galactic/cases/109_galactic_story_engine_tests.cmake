eawr_add_galactic_area_case(
    AREA galactic_area_campaign_transitions

    NAME galactic_story_engine_tests
    SOURCES story_engine_tests.cpp
    LIBS eawr::campaign eawr::platform eawr::checkpoint
)

add_test(NAME galactic_story_engine_contracts COMMAND galactic_area_campaign_transitions galactic_story_engine_tests "${CMAKE_CURRENT_BINARY_DIR}/story-engine")

eawr_add_galactic_area_case(
    AREA galactic_area_campaign_transitions
    NO_ARGS

    NAME galactic_story_engine_stock_tests
    SOURCES story_engine_stock_tests.cpp
    LIBS eawr::campaign eawr::platform eawr::checkpoint
)

eawr_add_game_data_test(NAME galactic_story_installed_type_names COMMAND galactic_area_campaign_transitions galactic_story_engine_tests --installed-type-names)
set_tests_properties(galactic_story_installed_type_names PROPERTIES LABELS game-data SKIP_RETURN_CODE 77 TIMEOUT 1800)

eawr_add_game_data_test(NAME galactic_story_engine_stock COMMAND galactic_area_campaign_transitions galactic_story_engine_stock_tests)
set_tests_properties(galactic_story_engine_stock PROPERTIES LABELS game-data TIMEOUT 1800)

# Its own executable: the campaign walk drives the galaxy through the viewer's map input helpers.
eawr_add_test_case(
    NAME galactic_story_battle_stock_tests
    SOURCES story_battle_stock_tests.cpp
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/apps/viewer/src"
    LIBS eawr::campaign eawr::platform eawr::checkpoint eawr::presentation
)

eawr_add_game_data_test(NAME galactic_story_battle_stock COMMAND galactic_story_battle_stock_tests)
set_tests_properties(galactic_story_battle_stock PROPERTIES LABELS game-data TIMEOUT 3600)
# The walk to mission 7, then the optional Bespin piracy story mission played to a win (LZ-05).
eawr_add_game_data_test(NAME galactic_story_battle_change_owner_stock COMMAND galactic_story_battle_stock_tests change_owner)
set_tests_properties(galactic_story_battle_change_owner_stock PROPERTIES LABELS game-data TIMEOUT 900)
eawr_add_game_data_test(NAME galactic_story_bespin_piracy_stock COMMAND galactic_story_battle_stock_tests bespin)
set_tests_properties(galactic_story_bespin_piracy_stock PROPERTIES LABELS game-data TIMEOUT 1800)
eawr_add_game_data_test(NAME galactic_story_tutorial_piracy_stock COMMAND galactic_story_battle_stock_tests tutorial)
set_tests_properties(galactic_story_tutorial_piracy_stock PROPERTIES LABELS game-data TIMEOUT 1200)
# Kessel's piracy mission through the corruption route, played to a win (BHR-09).
eawr_add_game_data_test(NAME galactic_story_battle_stock_kessel COMMAND galactic_story_battle_stock_tests kessel 30)
set_tests_properties(galactic_story_battle_stock_kessel PROPERTIES LABELS game-data TIMEOUT 900)
# An ordinary space battle of the story campaign shows the battle objectives plot's objective (WGT-31).
eawr_add_game_data_test(NAME galactic_story_sandbox_objectives_stock COMMAND galactic_story_battle_stock_tests sandbox)
set_tests_properties(galactic_story_sandbox_objectives_stock PROPERTIES LABELS game-data TIMEOUT 900)
# #13520: two humans fight, a third gives orders meanwhile; a machine that loads from inside the battle asks about the same galaxy.
eawr_add_game_data_test(NAME galactic_battle_galaxy_after_load_stock COMMAND galactic_story_battle_stock_tests battle_galaxy)
set_tests_properties(galactic_battle_galaxy_after_load_stock PROPERTIES LABELS game-data TIMEOUT 900)
# Mandalore's piracy mission, the campaign's first space battle, played to a win through the corruption route.
eawr_add_game_data_test(NAME galactic_story_mandalore_piracy_stock COMMAND galactic_story_battle_stock_tests mandalore)
set_tests_properties(galactic_story_mandalore_piracy_stock PROPERTIES LABELS game-data TIMEOUT 900)
# Kuat (mission 12) to the Super Star Destroyer; there the test destroys what the story counts, and the win ends the
# campaign for the Underworld (WST-39, WST-45).
eawr_add_game_data_test(NAME galactic_story_m12_end_stock COMMAND galactic_story_battle_stock_tests m12end 30)
set_tests_properties(galactic_story_m12_end_stock PROPERTIES LABELS game-data TIMEOUT 1800)
