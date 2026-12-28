# ThreadSanitizer (docs/build.md#data-race-check): reports two threads touching the same memory without a lock or an atomic.
# Off everywhere unless asked for; several times slower than a normal build, so never for a shipped or measured one.
option(EAWR_ENABLE_TSAN "Build with ThreadSanitizer (GCC or clang on Linux)" OFF)
if(EAWR_ENABLE_TSAN)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
        message(FATAL_ERROR "EAWR_ENABLE_TSAN needs GCC or clang on Linux")
    endif()
    # Every target, dependencies included: an uninstrumented library hides its own locks and reports false races.
    add_compile_options(-fsanitize=thread -g -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
    # GCC warns wherever a std::atomic_thread_fence is compiled (TSan does not model fences), and its flow analysis of
    # instrumented code reports an empty std::optional as uninitialised.
    foreach(flag IN ITEMS -Wno-tsan -Wno-maybe-uninitialized)
        add_compile_options("$<$<COMPILE_LANG_AND_ID:CXX,GNU>:${flag}>")
    endforeach()
endif()
