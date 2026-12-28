eawr_add_galactic_area_case(
    AREA galactic_area_game_session
    NO_ARGS

    NAME galactic_invasion_publication_tests
    SOURCES invasion_publication_tests.cpp
    LIBS eawr::campaign eawr::platform eawr::checkpoint
    TESTS galactic_invasion_publication
)

eawr_add_python_contract(python_presentation_renderer_live_launch_slot_roster tests.presentation.renderer.test_live_launch_slot_roster)
set_property(TEST python_presentation_renderer_live_launch_slot_roster APPEND PROPERTY LABELS compiler-test)


