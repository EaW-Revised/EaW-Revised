include("${CMAKE_CURRENT_LIST_DIR}/sources.cmake")

enable_language(C)

add_subdirectory(
    "${PROJECT_SOURCE_DIR}/third_party/lua"
    "${PROJECT_BINARY_DIR}/third_party/lua"
    EXCLUDE_FROM_ALL
)

add_library(eawr_script_text STATIC ${EAWR_SCRIPT_TEXT_SOURCES})
add_library(eawr::script_text ALIAS eawr_script_text)
target_include_directories(eawr_script_text PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>")
target_link_libraries(eawr_script_text PUBLIC eawr::core eawr::vfs)
target_compile_features(eawr_script_text PUBLIC cxx_std_20)
eawr_target_project_warnings(eawr_script_text)

add_library(
    eawr_script
    STATIC
        script_host.cpp
        script_host_api.cpp
        script_host_context.cpp
        wide_string.cpp
)
add_library(eawr::script ALIAS eawr_script)

target_include_directories(
    eawr_script
    PUBLIC
        "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
)
target_link_libraries(eawr_script PUBLIC eawr::core eawr::vfs eawr::script_text PRIVATE eawr::lua_502)
target_compile_features(eawr_script PUBLIC cxx_std_20)
eawr_target_project_warnings(eawr_script)

# Authoritative Lua numeric profile (#246, docs/lua-numeric-profile.md):
# integer-only binary64 backend, decimal conversion and the Q24 boundary.
add_library(eawr_script_numeric STATIC ${EAWR_SCRIPT_NUMERIC_SOURCES})
add_library(eawr::script_numeric ALIAS eawr_script_numeric)
target_include_directories(
    eawr_script_numeric
    PUBLIC
        "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
)
target_link_libraries(eawr_script_numeric PUBLIC eawr::core eawr::sim)
target_compile_features(eawr_script_numeric PUBLIC cxx_std_20)
eawr_target_project_warnings(eawr_script_numeric)

# C library replacements for the authoritative Lua build.
add_library(eawr_lua_502_sf_hooks STATIC ${EAWR_SFLUA_HOOKS_SOURCES})
target_include_directories(eawr_lua_502_sf_hooks PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sflua>")
target_link_libraries(eawr_lua_502_sf_hooks PUBLIC eawr::script_numeric)
target_compile_features(eawr_lua_502_sf_hooks PUBLIC cxx_std_20)
eawr_target_project_warnings(eawr_lua_502_sf_hooks)

# The unmodified upstream Lua 5.0.2 sources, compiled as C++ inside their own
# namespace through the wrappers in sflua/upstream. The P0 C runtime
# eawr::lua_502 is not affected.
function(eawr_add_sflua_library target_name)
    include("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/sources.cmake")
    add_library(${target_name} STATIC ${EAWR_SFLUA_SOURCES})
    target_include_directories(
        ${target_name}
        PUBLIC
            "$<BUILD_INTERFACE:${CMAKE_CURRENT_FUNCTION_LIST_DIR}/sflua>"
    )
    target_include_directories(
        ${target_name}
        SYSTEM PUBLIC
            "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/third_party/lua/include>"
    )
    target_include_directories(
        ${target_name}
        SYSTEM PRIVATE
            "${PROJECT_SOURCE_DIR}/third_party/lua/src"
            "${PROJECT_SOURCE_DIR}/third_party/lua/src/lib"
    )
    target_link_libraries(${target_name} PUBLIC eawr_lua_502_sf_hooks eawr::script_text)
    target_compile_features(${target_name} PUBLIC cxx_std_20)
    if(NOT MSVC)
        # Upstream relies on the same aliasing latitude as the P0 C build.
        target_compile_options(${target_name} PRIVATE -fno-strict-aliasing)
    endif()
    # An MSVC that drops the guard before a shift (legacy #3930, #1287) compiles the table sizing at /Od.
    eawr_msvc_guard_apply(${target_name} "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/sflua/upstream/ltable.cpp")
endfunction()

eawr_add_sflua_library(eawr_lua_502_sf)
add_library(eawr::lua_502_sf ALIAS eawr_lua_502_sf)

# Authoritative script scheduler (#247, docs/lua-sandbox.md): sandboxed
# instances of the soft-float profile, serviced per tick on the sim executor.
add_library(eawr_script_authoritative STATIC ${EAWR_SCRIPT_AUTHORITATIVE_SOURCES})
add_library(eawr::script_authoritative ALIAS eawr_script_authoritative)
target_include_directories(
    eawr_script_authoritative
    PUBLIC
        "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
)
target_link_libraries(
    eawr_script_authoritative
    PUBLIC eawr::core eawr::sim eawr::vfs eawr::script_numeric eawr::script_text
    PRIVATE eawr::lua_502_sf
)
target_compile_features(eawr_script_authoritative PUBLIC cxx_std_20)
eawr_target_project_warnings(eawr_script_authoritative)

# Mode-aware GC host around the same authoritative scheduler (ADR-012).
add_library(eawr_script_galactic STATIC ${EAWR_SCRIPT_GALACTIC_SOURCES})
add_library(eawr::script_galactic ALIAS eawr_script_galactic)
target_include_directories(eawr_script_galactic PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>")
target_link_libraries(eawr_script_galactic PUBLIC eawr::script_authoritative eawr::sim_galactic)
target_compile_features(eawr_script_galactic PUBLIC cxx_std_20)
eawr_target_project_warnings(eawr_script_galactic)

# The FoC tactical space AI host (#79, docs/behaviour/foc-tactical-ai.md "#79 host"):
# the retail space freestore script driven as the FoC engine drives it.
add_library(eawr_script_foc STATIC ${EAWR_SCRIPT_FOC_SOURCES})
add_library(eawr::script_foc ALIAS eawr_script_foc)
target_include_directories(
    eawr_script_foc
    PUBLIC
        "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
)
target_link_libraries(eawr_script_foc PUBLIC eawr::script_authoritative eawr::sim eawr::script_numeric eawr::sim_galactic)
target_compile_features(eawr_script_foc PUBLIC cxx_std_20)
eawr_target_project_warnings(eawr_script_foc)
