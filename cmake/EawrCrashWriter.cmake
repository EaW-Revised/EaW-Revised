# The same kit policy as the game heap, with an independent override. Leave the cache
# empty for automatic selection so a warm build follows a change of kit label.
set(EAWR_CRASH_WRITER_DEFAULT "" CACHE STRING "Windows crash writer: process, inside, or empty for the rule by kit label")
if(EAWR_CRASH_WRITER_DEFAULT STREQUAL "")
    if("${EAWR_KIT_LABEL}" STREQUAL "" OR "${EAWR_KIT_LABEL}" MATCHES "[.-]kit\\.[0-9]+$")
        set(EAWR_CRASH_WRITER_DEFAULT process)
    else()
        set(EAWR_CRASH_WRITER_DEFAULT inside)
    endif()
endif()
if(NOT EAWR_CRASH_WRITER_DEFAULT MATCHES "^(process|inside)$")
    message(FATAL_ERROR "EAWR_CRASH_WRITER_DEFAULT must be process, inside or empty")
endif()

if(WIN32)
    # The viewer and the installed launcher's parser and dispatch must agree on role availability.
    foreach(target IN ITEMS eawr_viewer eawr_shader_helper eawr_crash_handler_probe
                            eawr_launcher_core eawr_launcher_helper_role launcher_tests)
        add_compile_definitions("$<$<STREQUAL:$<TARGET_PROPERTY:NAME>,${target}>:EAWR_CRASH_WRITER_DEFAULT_PROCESS=$<STREQUAL:${EAWR_CRASH_WRITER_DEFAULT},process>>")
    endforeach()
endif()
