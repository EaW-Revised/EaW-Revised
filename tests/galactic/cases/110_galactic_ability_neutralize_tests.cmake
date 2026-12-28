eawr_add_galactic_area_case(
    AREA galactic_area_abilities

    NAME galactic_ability_neutralize_tests
    SOURCES ability_neutralize_tests.cpp
    LIBS eawr::campaign eawr::checkpoint eawr::platform
)

add_test(NAME galactic_ability_neutralize_contracts COMMAND galactic_area_abilities galactic_ability_neutralize_tests "${CMAKE_CURRENT_BINARY_DIR}/ability-neutralize")
