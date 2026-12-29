eawr_add_galactic_area_case(
    AREA galactic_area_checkpoint
    NO_ARGS
    NAME galactic_production_filter_tests
    SOURCES production_filter_tests.cpp
    LIBS eawr::checkpoint eawr::platform
    TESTS galactic_production_filter_contracts
)
