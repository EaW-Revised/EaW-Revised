eawr_add_galactic_area_case(
    AREA galactic_area_ai_commit

    NAME galactic_seat_admission_tests
    SOURCES seat_admission_tests.cpp
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/src/script/foc"
    LIBS eawr::campaign eawr::checkpoint eawr::script_foc eawr::platform
)
add_test(NAME galactic_seat_admission_contracts COMMAND galactic_area_ai_commit galactic_seat_admission_tests
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/other-build-saves/taken-faction-before-12717.save")
