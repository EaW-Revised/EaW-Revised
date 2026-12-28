# Link-time optimisation (ThinLTO) for release, kit and measuring builds. OFF, the default, changes no command line.
#
# Shared by the root build and the standalone viewer build. Include it before the first target: it sets directory options,
# so every library added afterwards is compiled to bitcode and every program that links them is optimised as a whole.
# That work is repeated for each program, so build only the programs you need (linux_cross_build.py --lto leaves the test
# executables out).
option(EAWR_LINK_TIME_OPTIMIZATION "Link-time optimisation with clang-cl and lld-link (slow links; not for everyday builds)" OFF)
set(EAWR_LINK_TIME_JOBS "" CACHE STRING "Threads one optimised link may use; empty leaves it to lld-link (every core)")

if(EAWR_LINK_TIME_OPTIMIZATION)
    get_filename_component(_eawr_lto_linker "${CMAKE_LINKER}" NAME)
    string(TOLOWER "${_eawr_lto_linker}" _eawr_lto_linker)
    if(NOT MSVC OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT _eawr_lto_linker MATCHES "^lld-link(\\.exe)?$")
        message(FATAL_ERROR "EAWR_LINK_TIME_OPTIMIZATION needs clang-cl and lld-link, found "
            "${CMAKE_CXX_COMPILER_ID} with linker '${CMAKE_LINKER}'")
    endif()
    if(NOT EAWR_LINK_TIME_JOBS MATCHES "^([1-9][0-9]*)?$")
        message(FATAL_ERROR "EAWR_LINK_TIME_JOBS must be a positive number or empty, found '${EAWR_LINK_TIME_JOBS}'")
    endif()
    add_compile_options("$<$<NOT:$<CONFIG:Debug>>:-flto=thin>")
    if(EAWR_LINK_TIME_JOBS)
        add_link_options("$<$<NOT:$<CONFIG:Debug>>:/opt:lldltojobs=${EAWR_LINK_TIME_JOBS}>")
    endif()
    # One optimised link already uses that many threads and the memory that goes with them, so links run one at a time.
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS eawr_link_time=1)
    set(CMAKE_JOB_POOL_LINK eawr_link_time)
    message(STATUS "Link-time optimisation: on")
endif()
