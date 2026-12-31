eawr_add_galactic_area_case(
    AREA galactic_area_game_session
    NO_ARGS
    NAME galactic_auto_resolve_profile_tests
    SOURCES auto_resolve_profile_tests.cpp
    LIBS eawr::campaign eawr::platform eawr::checkpoint
    TESTS galactic_auto_resolve_profiles
)
