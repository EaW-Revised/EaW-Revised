eawr_add_test_case(
    NAME galactic_auto_resolve_exchange_tests
    SOURCES auto_resolve_exchange_tests.cpp
    LIBS eawr::campaign eawr::platform eawr::script_foc
    TESTS galactic_auto_resolve_exchange
)
add_test(NAME galactic_auto_resolve_exchange_sweep COMMAND galactic_auto_resolve_exchange_tests --sweep)
set_tests_properties(galactic_auto_resolve_exchange_sweep PROPERTIES LABELS "batch-only" TIMEOUT 1800)
