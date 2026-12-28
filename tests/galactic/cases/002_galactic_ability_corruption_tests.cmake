eawr_add_galactic_area_case(
    AREA galactic_area_abilities

    NAME galactic_ability_corruption_tests
    SOURCES ability_corruption_tests.cpp
    LIBS eawr::campaign eawr::checkpoint eawr::platform
    TESTS galactic_ability_corruption_contracts
)

# WGCH-128: an installed mod's own tutorial steps that wait for a hero to land hear it plant corruption there.
eawr_add_game_data_test(NAME galactic_ability_corruption_mod_steps COMMAND galactic_area_abilities galactic_ability_corruption_tests
    --installed-mod 1397421866 "Conquests/Tutorials/Plots/Story_Plots_Sandbox_Tutorial_Underworld.xml" Underworld_Saboteur)
set_tests_properties(galactic_ability_corruption_mod_steps PROPERTIES LABELS "game-data;mod-data" TIMEOUT 900)
