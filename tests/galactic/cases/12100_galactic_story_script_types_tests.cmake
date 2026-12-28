# WST-45: the object types the story battles' scripts name, against the plain walk that reads every module again for every
# script. Each installed mode names its stack; a host without it skips (77).
eawr_add_test_case(
    NAME galactic_story_script_types_tests
    SOURCES story_script_types_tests.cpp
    LIBS eawr::campaign
    TESTS galactic_story_script_types
)
eawr_add_game_data_test(NAME galactic_story_script_types_stock COMMAND galactic_story_script_types_tests stock)
set_tests_properties(galactic_story_script_types_stock PROPERTIES LABELS game-data TIMEOUT 1800)
foreach(stack remake tr)
    eawr_add_game_data_test(NAME galactic_story_script_types_${stack} COMMAND galactic_story_script_types_tests ${stack})
    set_tests_properties(galactic_story_script_types_${stack} PROPERTIES LABELS "game-data;mod-data" TIMEOUT 1800 SKIP_RETURN_CODE 77)
endforeach()
