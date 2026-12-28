eawr_add_galactic_area_case(
    AREA galactic_area_ai_observation
    NO_ARGS

    NAME galactic_ai_refused_offer_resume_tests
    SOURCES ai_refused_offer_resume_tests.cpp
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/src/script/foc"
    LIBS eawr::checkpoint eawr::platform
)

# #10363: a campaign with a negative-time offer, saved and loaded, hashes like the one that kept running.
eawr_add_game_data_test(NAME galactic_ai_refused_offer_resume_stock COMMAND galactic_area_ai_observation galactic_ai_refused_offer_resume_tests)
set_tests_properties(galactic_ai_refused_offer_resume_stock PROPERTIES LABELS "game-data;observation" TIMEOUT 1800 RUN_SERIAL TRUE
    ENVIRONMENT "EAWR_VERIFY_GALACTIC_HASH=0")
