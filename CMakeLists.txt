cmake_minimum_required(VERSION 3.25)

include("${CMAKE_CURRENT_LIST_DIR}/cmake/EawrReleaseVersion.cmake")
project(
    EmpireAtWarRevised
    VERSION ${EAWR_RELEASE_VERSION}
    DESCRIPTION "Engine-independent foundation for Empire at War Revised"
    LANGUAGES CXX
)

include(CTest)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyScriptHashReuse.cmake")

option(EAWR_WARNINGS_AS_ERRORS "Treat warnings in EAWR project code as errors" ON)
option(EAWR_ENABLE_SHADER_BRIDGE_GATE "Build the external-DLL shader bridge experiment" OFF)
if(EAWR_ENABLE_SHADER_BRIDGE_GATE)
    add_subdirectory(tools/shader_bridge_gate)
endif()
# Land skirmish (#3776 L3): the skirmish setup and LAN lobby list land maps and start a land battle. OFF in
# release builds, so the shipped setup screen stays byte-identical; ON only in the dev-land preset or with -D.
option(EAWR_ENABLE_KIT_FLEET_GROUPING "Default Keep fleets together on in owner kits" OFF)
if(EAWR_ENABLE_KIT_FLEET_GROUPING)
    add_compile_definitions(EAWR_KIT_FLEET_GROUPING=1)
endif()
option(EAWR_ENABLE_LAND_SKIRMISH "Offer land maps in the skirmish setup and LAN lobby" OFF)
if(EAWR_ENABLE_LAND_SKIRMISH)
    add_compile_definitions(EAWR_LAND_SKIRMISH=1)
endif()
option(EAWR_ENABLE_SIM_BOUNDARY_CHECK "Run the compiler-backed simulation boundary checks" ON)
option(EAWR_INJECT_PROJECT_WARNING "Inject a deliberate project warning for CI verification" OFF)
set(EAWR_EXPECTED_ARCH "" CACHE STRING "Expected host architecture: x64 or arm64")
# Debug information in optimised MSVC and clang-cl builds, for profiling (path_bench --melee --profile,
# docs/worker-offload.md#benchmarks-and-profiles). It changes no generated code.
option(EAWR_DEBUG_SYMBOLS "Emit PDBs for shipped Windows binaries" OFF)

if(EAWR_EXPECTED_ARCH)
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" EAWR_SYSTEM_PROCESSOR_LOWER)
    if(EAWR_EXPECTED_ARCH STREQUAL "x64" AND NOT EAWR_SYSTEM_PROCESSOR_LOWER MATCHES "^(amd64|x86_64)$")
        message(FATAL_ERROR "Preset requires x64 execution, found ${CMAKE_SYSTEM_PROCESSOR}")
    elseif(EAWR_EXPECTED_ARCH STREQUAL "arm64" AND NOT EAWR_SYSTEM_PROCESSOR_LOWER MATCHES "^(aarch64|arm64)$")
        message(FATAL_ERROR "Preset requires native ARM64 execution, found ${CMAKE_SYSTEM_PROCESSOR}")
    elseif(NOT EAWR_EXPECTED_ARCH MATCHES "^(x64|arm64)$")
        message(FATAL_ERROR "EAWR_EXPECTED_ARCH must be x64, arm64, or empty")
    endif()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(EawrRandomTies)
include(EawrWarnings)
include(EawrMsvcMp)
# Debug configurations use the static release runtime unless EAWR_DEBUG_CRT is ON (cmake/EawrMsvcRuntime.cmake).
include(EawrMsvcRuntime)
# The owner's reserve switch: no local configure, build (of any target) or CTest while it is on.
include(EawrReserveGuard)
# An MSVC that drops the guard in front of a shift crashes the first Lua state (legacy #3930, #1287).
include(EawrMsvcGuard)

include(EawrSymbols)
# Opt-in link-time optimisation of everything below (cmake/EawrLinkTime.cmake).
include(EawrLinkTime)
include(EawrThreadSanitizer)

add_subdirectory(src/core)
add_subdirectory(src/sim)
add_subdirectory(src/sim/galactic)
add_subdirectory(src/net)
add_subdirectory(src/vfs)
add_subdirectory(src/data)
add_subdirectory(src/assets)
add_subdirectory(src/data/ui)
add_subdirectory(src/script)
add_subdirectory(src/platform)
add_subdirectory(src/platform/game_heap)
add_subdirectory(src/presentation)
add_subdirectory(src/presentation/ui)
add_subdirectory(src/scene)
add_subdirectory(src/units)
add_subdirectory(src/battle)
add_subdirectory(src/skirmish)
add_subdirectory(src/platform/net)
add_subdirectory(src/checkpoint)
add_subdirectory(src/campaign)
add_subdirectory(src/mods)
add_subdirectory(apps/sim_headless)
add_subdirectory(apps/sim_bench)
add_subdirectory(apps/gc_bench)
add_subdirectory(apps/path_bench)
add_subdirectory(apps/asset_scan)
add_subdirectory(apps/asset_validate)
add_subdirectory(apps/script_smoke)
add_subdirectory(apps/xml_scan)
add_subdirectory(apps/scene_scan)
add_subdirectory(apps/sky_scan)
add_subdirectory(apps/unit_scan)
add_subdirectory(apps/hud_movie_prepare)
# EAWR.exe (Windows) / eawr (Linux), the first-run launcher of the player package (#3962), and the mod manager's
# stdio service with its load-check helper.
add_subdirectory(apps/launcher)
add_subdirectory(apps/mods_service)
add_subdirectory(apps/mods_loadcheck)
if(EAWR_ENABLE_RELAY)
    add_subdirectory(apps/relay_server)
    if(EAWR_ENABLE_GNS)
        add_subdirectory(apps/online_test)
    endif()
endif()

# These tools are shipped by tools/release/package_release.py (TOOLS). The player
# launcher ships separately. Keep private retention on exactly these targets.
if(MSVC)
    set(EAWR_SYMBOL_TARGETS sim_headless sim_bench path_bench asset_scan asset_validate
        xml_scan scene_scan sky_scan unit_scan script_smoke hud_movie_prepare)
    if(WIN32)
        list(APPEND EAWR_SYMBOL_TARGETS eawr_launcher eawr_mods_start)
    endif()
    set(EAWR_SYMBOL_INPUTS "")
    foreach(target IN LISTS EAWR_SYMBOL_TARGETS)
        eawr_target_symbols(${target})
        string(APPEND EAWR_SYMBOL_INPUTS "$<TARGET_FILE:${target}>\n")
    endforeach()
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/eawr-symbol-inputs-$<CONFIG>.txt"
        CONTENT "$<$<BOOL:${EAWR_DEBUG_SYMBOLS}>:${EAWR_SYMBOL_INPUTS}>")
endif()

if(BUILD_TESTING)
    # fast, slow, gpu and ci-tools CTest labels (#307).
    include(EawrTestTiers)
    include(EawrPythonContracts)
    # Test executables build at a lower optimisation level than the code they test: most of a test file's compile time
    # goes into optimising the templates it instantiates. The libraries and tools the tests link keep the build type's
    # level. Empty keeps the build type's level for the tests too. GCC and clang only; MSVC builds are unchanged.
    set(EAWR_TEST_OPTIMIZATION "-O1" CACHE STRING
        "Optimisation flag for test executables in optimised GCC and clang builds; empty keeps the build type's")
    if(EAWR_TEST_OPTIMIZATION AND NOT MSVC)
        add_compile_options("$<$<NOT:$<CONFIG:Debug>>:${EAWR_TEST_OPTIMIZATION}>")
        # Less optimised, GCC 14's flow warnings report false positives in the standard library code a test inlines:
        # copies of an empty std::optional, and the allocation-counting tests' own operator new and delete. The
        # libraries keep these warnings.
        foreach(flag IN ITEMS -Wno-maybe-uninitialized -Wno-mismatched-new-delete -Wno-free-nonheap-object)
            add_compile_options("$<$<AND:$<COMPILE_LANG_AND_ID:CXX,GNU>,$<NOT:$<CONFIG:Debug>>>:${flag}>")
        endforeach()
    endif()
    add_subdirectory(tests/core)
    add_subdirectory(tests/net)
    if(EAWR_ENABLE_RELAY AND EAWR_ENABLE_GNS)
        add_subdirectory(tests/online_test)
    endif()
    add_subdirectory(tests/vfs)
    add_subdirectory(tests/mods)
    add_subdirectory(tests/math)
    add_subdirectory(tests/inventory)
    add_subdirectory(tests/assets)
    add_subdirectory(tests/ui)
    add_subdirectory(tests/replay)
    add_subdirectory(tests/fidelity)
    add_subdirectory(tests/fog)
    add_subdirectory(tests/script)
    add_subdirectory(tests/data)
    add_subdirectory(tests/ci)
    add_subdirectory(apps/launcher/tests)
    add_subdirectory(tests/mods_service)
    add_subdirectory(tests/presentation/particles)
    add_subdirectory(tests/presentation/animation)
    add_subdirectory(tests/presentation/audio)
    add_subdirectory(tests/presentation/camera)
    add_subdirectory(tests/presentation/model_preview)
    add_subdirectory(tests/presentation/fog)
    add_subdirectory(tests/presentation/lighting)
    add_subdirectory(tests/presentation/terrain)
    add_subdirectory(tests/presentation/space)
    add_subdirectory(tests/presentation/renderer)
    add_subdirectory(tests/scene)
    add_subdirectory(tests/units)
    add_subdirectory(tests/skirmish)
    add_subdirectory(tests/galactic)
    add_subdirectory(tests/shaders)
    add_subdirectory(tests/galactic/checkpoint)
    add_subdirectory(tests/validation/p1_capture)
    add_subdirectory(tests/presentation/godot)
    add_subdirectory(tests/presentation/p1_capture)
    add_subdirectory(tests/presentation)
    eawr_check_test_tiers()
endif()
