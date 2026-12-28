eawr_add_galactic_area_case(
    AREA galactic_area_campaign_transitions
    NO_ARGS

    NAME galactic_raid_live_tests
    SOURCES raid_live_tests.cpp
    LIBS eawr::campaign eawr::platform eawr::checkpoint
    TESTS galactic_raid_live_stock
)
# #6152: one stock solo raid, launched, moved, landed and auto-resolved on 1 and 4 workers.
set_tests_properties(galactic_raid_live_stock PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 1800 LABELS game-data)
# The same raid over Republic at War, which lists two names in Raid_Force_Required_Faction (CGS-25: no required faction).
add_test(NAME galactic_raid_live_raw COMMAND galactic_area_campaign_transitions galactic_raid_live_tests)
set_tests_properties(galactic_raid_live_raw PROPERTIES SKIP_REGULAR_EXPRESSION "SKIPPED:" TIMEOUT 1800 LABELS "game-data;mod-data"
    ENVIRONMENT "EAWR_RAID_MOD_ID=1129810972;EAWR_RAID_CAMPAIGN=Sandbox_Rush_Empire")
