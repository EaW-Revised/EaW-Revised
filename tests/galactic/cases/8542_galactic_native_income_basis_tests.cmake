# PF #8542: the shadow view's incremental income projection equals the full projection.
eawr_add_test_case(
    NAME galactic_native_income_basis_tests
    SOURCES native_income_basis_tests.cpp
    INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/src/sim/galactic"
    LIBS eawr::sim_galactic
    TESTS galactic_native_income_basis_contracts
)
