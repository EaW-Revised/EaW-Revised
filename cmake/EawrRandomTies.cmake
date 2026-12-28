# #4333: a determinism check that finds a sort whose result depends on how equal elements happen to be ordered. libc++
# shuffles the input of std::sort, std::partial_sort and std::nth_element before it sorts, so such an order differs
# between two runs. The extensive hardening mode also stops on out-of-range access and broken iterators. The debug mode
# above it calls every comparator twice, which breaks tests that count comparisons (tactical_pad_contracts).
# The shuffle's seed is the address of a variable, so every process has another one (`random_sort_ties` proves it).
option(EAWR_RANDOM_TIES "Build against libc++ with random order of equal elements in sorts (Clang on Linux; never ships)" OFF)
if(EAWR_RANDOM_TIES)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "EAWR_RANDOM_TIES needs Clang on Linux with its libc++")
    endif()
    # This libc++ has no floating-point from_chars; the code path for Apple's libc++ stands in.
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-stdlib=libc++>" "$<$<COMPILE_LANGUAGE:CXX>:-fexperimental-library>"
        -D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE -D_LIBCPP_DEBUG_RANDOMIZE_UNSPECIFIED_STABILITY
        -DEAWR_TEST_C_LOCALE_FROM_CHARS=)
    add_link_options(-stdlib=libc++ -fexperimental-library)
endif()
