# #10403: a mod whose manifest leaves out the expansion's Config archive starts a campaign; the stock AI closure keeps only what is mounted (synthetic).
eawr_add_galactic_area_case(
    AREA galactic_area_ai_execution
    NO_ARGS

    NAME galactic_ai_mounted_required_xml_tests
    SOURCES ai_mounted_required_xml_tests.cpp
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/src/script/foc"
    LIBS eawr::script_foc eawr::campaign eawr::platform
    TESTS galactic_ai_mounted_required_xml_contracts
)
