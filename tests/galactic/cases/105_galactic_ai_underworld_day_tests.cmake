eawr_add_galactic_area_case(
    AREA galactic_area_ai_observation

    NAME galactic_ai_underworld_day_tests
    SOURCES ai_underworld_day_tests.cpp
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/src/script/foc"
    LIBS eawr::checkpoint eawr::platform
)

eawr_add_game_data_test(NAME galactic_ai_underworld_day_stock COMMAND galactic_area_ai_observation galactic_ai_underworld_day_tests 5400)
eawr_add_game_data_test(NAME galactic_ai_underworld_day_workers COMMAND galactic_area_ai_observation galactic_ai_underworld_day_tests --equality 1800)
set_tests_properties(galactic_ai_underworld_day_stock galactic_ai_underworld_day_workers PROPERTIES LABELS "game-data;observation"
    TIMEOUT 14400 RUN_SERIAL TRUE ENVIRONMENT "EAWR_VERIFY_GALACTIC_HASH=0")

# The same observation on the synchronous reference schedule (see 104_galactic_ai_synchronized_day_tests.cmake).
eawr_add_game_data_test(NAME galactic_ai_underworld_day_reference COMMAND galactic_area_ai_observation galactic_ai_underworld_day_tests 5400)
set_tests_properties(galactic_ai_underworld_day_reference PROPERTIES LABELS "game-data;observation"
    TIMEOUT 14400 RUN_SERIAL TRUE ENVIRONMENT "EAWR_VERIFY_GALACTIC_HASH=0;EAWR_GCAI_TEST_SCHEDULE=reference")

# WGCH-167: ten game minutes, successful ability uses exclude initial owned-planet corruption.
eawr_add_game_data_test(NAME galactic_ai_corruption_stock COMMAND galactic_area_ai_observation galactic_ai_underworld_day_tests
    18000 Sandbox_Equal_Footing_Empire corruption)
set_tests_properties(galactic_ai_corruption_stock PROPERTIES LABELS "game-data;observation;batch-only"
    TIMEOUT 14400 RUN_SERIAL TRUE ENVIRONMENT "EAWR_VERIFY_GALACTIC_HASH=0")

# Async step 3 exit (the M2 gate) on a mod campaign: late inline against early inline (adoptK), every tick and every counter.
eawr_add_game_data_test(NAME galactic_ai_underworld_day_raw_late COMMAND galactic_area_ai_observation galactic_ai_underworld_day_tests
    5400 Sandbox_The_Clone_Wars_Rebel)
set_tests_properties(galactic_ai_underworld_day_raw_late PROPERTIES LABELS "game-data;mod-data;observation;batch-only"
    TIMEOUT 21600 RUN_SERIAL TRUE SKIP_RETURN_CODE 77 ENVIRONMENT "EAWR_VERIFY_GALACTIC_HASH=0;EAWR_AI_DAY_MOD_ID=1129810972;EAWR_GCAI_TEST_SCHEDULE=late")
eawr_add_game_data_test(NAME galactic_ai_underworld_day_remake_late COMMAND galactic_area_ai_observation galactic_ai_underworld_day_tests
    5400 GC_Standard_Web_Way_Imperial)
set_tests_properties(galactic_ai_underworld_day_remake_late PROPERTIES LABELS "game-data;mod-data;observation;batch-only"
    TIMEOUT 21600 RUN_SERIAL TRUE SKIP_RETURN_CODE 77 ENVIRONMENT "EAWR_VERIFY_GALACTIC_HASH=0;EAWR_AI_DAY_MOD_ID=1770851727;EAWR_GCAI_TEST_SCHEDULE=late")

# The first four windows (15 ticks each) of the Remake late-inline day (the divergence probe: prints the first differing tick and
# component). The run ends on a window's last tick: before it the late arm has not counted the open window's refusals yet.
eawr_add_game_data_test(NAME galactic_ai_underworld_day_remake_late_head COMMAND galactic_area_ai_observation galactic_ai_underworld_day_tests
    60 GC_Standard_Web_Way_Imperial)
set_tests_properties(galactic_ai_underworld_day_remake_late_head PROPERTIES LABELS "game-data;mod-data;observation;batch-only"
    TIMEOUT 3600 RUN_SERIAL TRUE SKIP_RETURN_CODE 77 ENVIRONMENT "EAWR_VERIFY_GALACTIC_HASH=0;EAWR_AI_DAY_MOD_ID=1770851727;EAWR_GCAI_TEST_SCHEDULE=late")

eawr_add_game_data_test(NAME galactic_ai_underworld_day_raw COMMAND galactic_area_ai_observation galactic_ai_underworld_day_tests
    5400 Sandbox_The_Clone_Wars_Rebel)
set_tests_properties(galactic_ai_underworld_day_raw PROPERTIES LABELS "game-data;mod-data;observation;batch-only"
    TIMEOUT 14400 RUN_SERIAL TRUE ENVIRONMENT "EAWR_VERIFY_GALACTIC_HASH=0;EAWR_AI_DAY_MOD_ID=1129810972")
