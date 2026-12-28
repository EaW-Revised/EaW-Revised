find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
find_package(Threads REQUIRED)

add_executable(core_from_chars_tests from_chars_tests.cpp)
target_link_libraries(core_from_chars_tests PRIVATE eawr::core)
target_compile_features(core_from_chars_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_from_chars_tests)
add_test(NAME core_from_chars_contracts COMMAND core_from_chars_tests)

add_executable(core_trace_file_tests trace_file_tests.cpp)
target_link_libraries(core_trace_file_tests PRIVATE eawr::core)
eawr_target_project_warnings(core_trace_file_tests)
add_test(NAME core_trace_file COMMAND core_trace_file_tests "${CMAKE_CURRENT_BINARY_DIR}/trace-file")

add_executable(core_load_note_tests load_note_tests.cpp)
target_link_libraries(core_load_note_tests PRIVATE eawr::core eawr::platform)
eawr_target_project_warnings(core_load_note_tests)
add_test(NAME core_load_notes COMMAND core_load_note_tests "${CMAKE_CURRENT_BINARY_DIR}/load-note-user")

add_executable(core_log_cleanup_tests log_cleanup_tests.cpp)
target_link_libraries(core_log_cleanup_tests PRIVATE eawr::platform)
eawr_target_project_warnings(core_log_cleanup_tests)
add_test(NAME core_log_cleanup COMMAND core_log_cleanup_tests "${CMAKE_CURRENT_BINARY_DIR}/log-cleanup")

add_executable(core_degradation_ledger_tests degradation_ledger_tests.cpp)
target_link_libraries(core_degradation_ledger_tests PRIVATE eawr::core eawr::platform eawr::sim eawr::assets eawr::vfs)
target_compile_features(core_degradation_ledger_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_degradation_ledger_tests)
add_test(NAME core_degradation_ledger COMMAND core_degradation_ledger_tests "${CMAKE_CURRENT_BINARY_DIR}/dl")

add_executable(core_flat_id_map_tests flat_id_map_tests.cpp)
target_link_libraries(core_flat_id_map_tests PRIVATE eawr::core)
target_compile_features(core_flat_id_map_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_flat_id_map_tests)
add_test(NAME core_flat_id_map_contracts COMMAND core_flat_id_map_tests)

add_executable(core_abandoned_work_tests abandoned_work_tests.cpp)
target_link_libraries(core_abandoned_work_tests PRIVATE eawr::core Threads::Threads)
target_compile_features(core_abandoned_work_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_abandoned_work_tests)
add_test(NAME core_abandoned_work_contracts COMMAND core_abandoned_work_tests)

add_executable(core_load_quit_tests load_quit_tests.cpp)
target_include_directories(core_load_quit_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_link_libraries(core_load_quit_tests PRIVATE eawr::core Threads::Threads)
target_compile_features(core_load_quit_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_load_quit_tests)
add_test(NAME core_load_quit_contracts COMMAND core_load_quit_tests)

add_executable(core_exit_watchdog_tests exit_watchdog_tests.cpp)
target_link_libraries(core_exit_watchdog_tests PRIVATE eawr::core Threads::Threads)
target_compile_features(core_exit_watchdog_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_exit_watchdog_tests)
add_test(NAME core_exit_watchdog_contracts COMMAND core_exit_watchdog_tests)
add_test(NAME core_exit_watchdog_wiring_contracts
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_exit_watchdog_armed.py")

add_executable(core_stop_thread_tests stop_thread_tests.cpp)
target_link_libraries(core_stop_thread_tests PRIVATE eawr::core Threads::Threads)
target_compile_features(core_stop_thread_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_stop_thread_tests)
add_test(NAME core_stop_thread_contracts COMMAND core_stop_thread_tests)

add_executable(core_heap_optional_tests heap_optional_tests.cpp)
target_link_libraries(core_heap_optional_tests PRIVATE eawr::core)
target_compile_features(core_heap_optional_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_heap_optional_tests)
add_test(NAME core_heap_optional_contracts COMMAND core_heap_optional_tests)

add_executable(core_heap_compaction_tests heap_compaction_tests.cpp)
target_link_libraries(core_heap_compaction_tests PRIVATE eawr::core Threads::Threads)
target_compile_features(core_heap_compaction_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_heap_compaction_tests)
add_test(NAME core_heap_compaction_contracts COMMAND core_heap_compaction_tests)
add_test(NAME core_heap_compaction_hook_contracts
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_heap_compaction_hook.py")

# One process per allocator: the choice is made once, at the first allocation.
add_executable(core_game_heap_tests game_heap_tests.cpp)
target_link_libraries(core_game_heap_tests PRIVATE eawr_game_heap Threads::Threads)
target_compile_features(core_game_heap_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_game_heap_tests)
foreach(heap mimalloc system)
    add_test(NAME core_game_heap_${heap}_contracts COMMAND core_game_heap_tests ${heap})
    set_tests_properties(core_game_heap_${heap}_contracts PROPERTIES ENVIRONMENT "EAWR_GAME_HEAP=${heap}")
endforeach()
add_test(NAME core_game_heap_wiring_contracts
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_game_heap_wiring.py")

add_executable(core_perf_diag_tests perf_diag_tests.cpp)
target_link_libraries(core_perf_diag_tests PRIVATE eawr::core Threads::Threads)
target_compile_features(core_perf_diag_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_perf_diag_tests)
add_test(NAME core_perf_diag_contracts COMMAND core_perf_diag_tests)

add_executable(core_perf_diag_feed_tests perf_diag_feed_tests.cpp)
target_link_libraries(core_perf_diag_feed_tests PRIVATE eawr::core Threads::Threads)
target_compile_features(core_perf_diag_feed_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_perf_diag_feed_tests)
add_test(NAME core_perf_diag_feed_contracts COMMAND core_perf_diag_feed_tests)

add_executable(tests main.cpp)
target_link_libraries(tests PRIVATE eawr::core eawr::sim)
target_compile_features(tests PRIVATE cxx_std_20)
eawr_target_project_warnings(tests)

add_test(NAME core_contracts COMMAND tests)
add_executable(core_sha256_tests sha256_tests.cpp)
target_link_libraries(core_sha256_tests PRIVATE eawr::core)
target_compile_features(core_sha256_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_sha256_tests)
add_executable(core_gc_load_trace_tests gc_load_trace_tests.cpp)
target_link_libraries(core_gc_load_trace_tests PRIVATE eawr::core)
target_compile_features(core_gc_load_trace_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_gc_load_trace_tests)
add_test(NAME core_gc_load_trace_contracts COMMAND core_gc_load_trace_tests)
add_test(NAME core_sha256_contracts COMMAND core_sha256_tests)
add_test(NAME core_sha256_scalar_contracts COMMAND core_sha256_tests)
set_tests_properties(core_sha256_scalar_contracts PROPERTIES ENVIRONMENT "EAWR_SHA256_BACKEND=scalar")
add_test(NAME core_sha256_hex_microbench COMMAND core_sha256_tests --hex-benchmark)
set_tests_properties(core_sha256_hex_microbench PROPERTIES LABELS "benchmark;batch-only" RUN_SERIAL TRUE)
add_executable(core_sha256_live_tests sha256_live_tests.cpp)
target_link_libraries(core_sha256_live_tests PRIVATE eawr::platform eawr::script_authoritative)
target_compile_features(core_sha256_live_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_sha256_live_tests)
add_test(NAME core_sha256_live_pair COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/sha256_pair.py" --program "$<TARGET_FILE:core_sha256_live_tests>"
    --out "${PROJECT_BINARY_DIR}/sha256-profile.json")
set_tests_properties(core_sha256_live_pair PROPERTIES RUN_SERIAL TRUE LABELS "long;batch-only" TIMEOUT 2400)
add_test(NAME sim_headless_help COMMAND sim_headless --help)
set_tests_properties(sim_headless_help PROPERTIES PASS_REGULAR_EXPRESSION "Usage: sim_headless")

option(EAWR_BOUNDARY_RESULT_CACHE
    "Let the compiler-backed boundary checks reuse the result of a file whose every input is unchanged" ON)
set(_eawr_boundary_cache_args "")
set(_eawr_lua_boundary_cache_args "")
if(EAWR_BOUNDARY_RESULT_CACHE)
    # tools/boundary_cache.py: entries are keyed by the content of everything Clang read for a file.
    set(_eawr_boundary_cache_args --cache-dir "${CMAKE_CURRENT_BINARY_DIR}/boundary-cache/sim")
    set(_eawr_lua_boundary_cache_args --cache-dir "${CMAKE_CURRENT_BINARY_DIR}/boundary-cache/lua")
endif()

if(EAWR_ENABLE_SIM_BOUNDARY_CHECK)
    # Clang's automatic VS discovery can select a newer MSVC STL than the
    # toolset used by this CMake build. Probe and test against the same STL.
    unset(_eawr_sim_boundary_clangxx CACHE) # cached by configures before the probe existed
    set(_eawr_clang_candidates)
    if(EAWR_CLANGXX)
        list(APPEND _eawr_clang_candidates "${EAWR_CLANGXX}")
    else()
        if(WIN32)
            # Prefer a standalone LLVM install over Visual Studio's bundled
            # clang, which can lag behind a newer Microsoft STL on the same
            # machine.
            set(_eawr_llvm_dirs)
            foreach(_eawr_program_files IN ITEMS ProgramW6432 ProgramFiles)
                if(DEFINED ENV{${_eawr_program_files}})
                    file(TO_CMAKE_PATH "$ENV{${_eawr_program_files}}/LLVM/bin" _eawr_llvm_dir)
                    list(APPEND _eawr_llvm_dirs "${_eawr_llvm_dir}")
                endif()
            endforeach()
            unset(_eawr_clang_candidate)
            find_program(_eawr_clang_candidate NAMES clang++ clang-cl
                PATHS ${_eawr_llvm_dirs} NO_DEFAULT_PATH NO_CACHE)
            if(_eawr_clang_candidate)
                list(APPEND _eawr_clang_candidates "${_eawr_clang_candidate}")
            endif()
        endif()
        unset(_eawr_clang_candidate)
        find_program(_eawr_clang_candidate NAMES clang++ clang-cl NO_CACHE)
        if(_eawr_clang_candidate)
            list(APPEND _eawr_clang_candidates "${_eawr_clang_candidate}")
        endif()
        list(REMOVE_DUPLICATES _eawr_clang_candidates)
    endif()
    if(NOT _eawr_clang_candidates)
        message(FATAL_ERROR
            "The simulation-boundary checks need clang++ or clang-cl, but none was found "
            "on PATH. Install LLVM or set EAWR_CLANGXX to a clang++ or clang-cl executable."
        )
    endif()

    set(_eawr_clang_toolset_dir "")
    if(WIN32)
        file(TO_CMAKE_PATH "${CMAKE_CXX_COMPILER}" _eawr_cxx_compiler_path)
        if(_eawr_cxx_compiler_path MATCHES "^(.*/VC/Tools/MSVC/[^/]+)/bin/[^/]+/[^/]+/cl\\.exe$")
            set(_eawr_clang_toolset_dir "${CMAKE_MATCH_1}")
        elseif(CMAKE_GENERATOR_INSTANCE)
            # Visual Studio's ClangCL compiler path has no MSVC version in it.
            # Respect an explicit -T version, otherwise use this instance's default.
            if(CMAKE_VS_PLATFORM_TOOLSET_VERSION)
                set(_eawr_toolset_version "${CMAKE_VS_PLATFORM_TOOLSET_VERSION}")
            else()
                set(_eawr_toolset_version_file
                    "${CMAKE_GENERATOR_INSTANCE}/VC/Auxiliary/Build/Microsoft.VCToolsVersion.default.txt")
                if(EXISTS "${_eawr_toolset_version_file}")
                    file(STRINGS "${_eawr_toolset_version_file}" _eawr_toolset_version LIMIT_COUNT 1)
                    string(STRIP "${_eawr_toolset_version}" _eawr_toolset_version)
                endif()
            endif()
            if(_eawr_toolset_version)
                set(_eawr_clang_toolset_dir
                    "${CMAKE_GENERATOR_INSTANCE}/VC/Tools/MSVC/${_eawr_toolset_version}")
            endif()
        elseif(DEFINED ENV{VCToolsInstallDir})
            # clang-cl under Ninja (windows-clang-ninja) runs in a developer environment.
            file(TO_CMAKE_PATH "$ENV{VCToolsInstallDir}" _eawr_clang_toolset_dir)
            string(REGEX REPLACE "/$" "" _eawr_clang_toolset_dir "${_eawr_clang_toolset_dir}")
        endif()
        if(CMAKE_GENERATOR MATCHES "^Visual Studio" AND NOT _eawr_clang_toolset_dir)
            message(FATAL_ERROR "The simulation-boundary checks could not determine the Visual Studio MSVC toolset used by CMake.")
        endif()
        if(_eawr_clang_toolset_dir AND NOT EXISTS "${_eawr_clang_toolset_dir}/include/yvals_core.h")
            message(FATAL_ERROR "The simulation-boundary checks could not find the CMake MSVC toolset at ${_eawr_clang_toolset_dir}.")
        endif()
        if(_eawr_clang_toolset_dir)
            # Clang's MSVC driver consults VCToolsInstallDir before VS discovery.
            # Use it for both the configure probe and each CTest subprocess.
            set(_eawr_clang_toolset_env "VCToolsInstallDir=${_eawr_clang_toolset_dir}/")
            message(STATUS "Simulation-boundary checks use MSVC toolset: ${_eawr_clang_toolset_dir}")
        endif()
    endif()

    # Probe compiler/STL compatibility with bounded input. The complete project
    # boundary remains a CTest gate, rather than running during every configure.
    set(_eawr_clang_probe "${CMAKE_CURRENT_BINARY_DIR}/sim_boundary_clang_probe.cpp")
    file(WRITE "${_eawr_clang_probe}"
        "#include <cstdint>\n#include <string>\n#include <vector>\nint main() { return 0; }\n"
    )
    set(_eawr_sim_boundary_clangxx "")
    set(_eawr_clang_rejections "")
    foreach(_eawr_candidate IN LISTS _eawr_clang_candidates)
        if(WIN32)
            # Exercise the boundary checker's AST options and project includes
            # on one representative TU, alongside the small STL smoke probe.
            execute_process(
                COMMAND "${CMAKE_COMMAND}" -E env ${_eawr_clang_toolset_env}
                    "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/check_sim_boundary.py"
                    --root "${PROJECT_SOURCE_DIR}" --clang "${_eawr_candidate}"
                    --files "${_eawr_clang_probe}" "src/sim/world.cpp"
                RESULT_VARIABLE _eawr_probe_result
                OUTPUT_VARIABLE _eawr_probe_output
                ERROR_VARIABLE _eawr_probe_output
            )
        else()
            execute_process(
                COMMAND "${_eawr_candidate}" -std=c++20 -fsyntax-only -fno-color-diagnostics
                    "${_eawr_clang_probe}"
                RESULT_VARIABLE _eawr_probe_result
                OUTPUT_VARIABLE _eawr_probe_output
                ERROR_VARIABLE _eawr_probe_output
            )
        endif()
        if("${_eawr_probe_result}" STREQUAL "0")
            set(_eawr_sim_boundary_clangxx "${_eawr_candidate}")
            break()
        endif()
        if(WIN32 AND _eawr_probe_output MATCHES "simulation boundary rejected"
           AND NOT _eawr_probe_output MATCHES "SIM_BOUNDARY_COMPILE_ERROR")
            # Clang parsed the probe; the source itself violates the boundary.
            message(FATAL_ERROR
                "The simulation-boundary check ran with ${_eawr_candidate} and rejected the "
                "source tree (not a Clang problem; fix the violation, do not set EAWR_CLANGXX):\n"
                "${_eawr_probe_output}"
            )
        endif()
        string(REGEX MATCH "[^\n]*error[^\n]*" _eawr_probe_error "${_eawr_probe_output}")
        if(NOT _eawr_probe_error)
            set(_eawr_probe_error "${_eawr_probe_result} ${_eawr_probe_output}")
        endif()
        string(APPEND _eawr_clang_rejections "\n  ${_eawr_candidate}: ${_eawr_probe_error}")
    endforeach()
    if(NOT _eawr_sim_boundary_clangxx)
        if(WIN32)
            message(FATAL_ERROR
                "The simulation-boundary checks found no Clang that parses the compatibility probe "
                "with CMake's C++ standard library:${_eawr_clang_rejections}\n"
                "Set EAWR_CLANGXX to a newer clang++ or clang-cl executable, such as the "
                "clang++.exe of a current LLVM release."
            )
        else()
            message(FATAL_ERROR
                "The simulation-boundary checks found no Clang that compiles against this "
                "machine's C++ standard library:${_eawr_clang_rejections}\n"
                "Set EAWR_CLANGXX to a newer clang++ or clang-cl executable, such as the "
                "clang++.exe of a current LLVM release."
            )
        endif()
    endif()

    execute_process(
        COMMAND "${_eawr_sim_boundary_clangxx}" --version
        OUTPUT_VARIABLE _eawr_clang_version_output
        ERROR_QUIET
    )
    string(REGEX MATCH "clang version[ \t]+[0-9][0-9.]*" _eawr_clang_version "${_eawr_clang_version_output}")
    message(STATUS "Simulation-boundary checks use ${_eawr_clang_version}: ${_eawr_sim_boundary_clangxx}")

    add_test(
        NAME sim_boundary_project
        COMMAND
            "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/check_sim_boundary.py"
            --root "${PROJECT_SOURCE_DIR}"
            --clang "${_eawr_sim_boundary_clangxx}"
            --jobs 4
            ${_eawr_boundary_cache_args}
    )
    # A run without its result cache parses every simulation source: 666 s alone on a build host, over CTest's default 1500 s on a shared one.
    set_tests_properties(sim_boundary_project PROPERTIES PROCESSORS 4 TIMEOUT 3600)
    add_test(
        NAME sim_boundary_fixtures
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_sim_boundary.py"
            --root "${PROJECT_SOURCE_DIR}"
            --clang "${_eawr_sim_boundary_clangxx}"
    )
    add_test(
        NAME sim_boundary_supplemental
        COMMAND
            "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/acceptance/p0_01/run_boundary_supplemental.py"
            --root "${PROJECT_SOURCE_DIR}"
            --clang "${_eawr_sim_boundary_clangxx}"
    )
    foreach(_suffix project fixtures supplemental)
        string(CONCAT _compiler_test "sim" "_boundary_" "${_suffix}")
        set_property(TEST "${_compiler_test}" APPEND PROPERTY LABELS compiler-test)
    endforeach()
    if(_eawr_clang_toolset_env)
        set_tests_properties(
            sim_boundary_project sim_boundary_fixtures sim_boundary_supplemental
            PROPERTIES ENVIRONMENT "${_eawr_clang_toolset_env}")
    endif()
endif()

add_test(NAME presentation_session_boundary
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/check_presentation_boundary.py"
        --root "${PROJECT_SOURCE_DIR}")
add_test(NAME presentation_session_boundary_fixtures
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_presentation_boundary.py")
add_test(NAME boundary_configure_contracts
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_boundary_configure.py")
add_test(NAME boundary_cache_contracts
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_boundary_cache.py")

if(EAWR_ENABLE_SIM_BOUNDARY_CHECK)
    # The authoritative Lua path (#246) has its own float-free check; it
    # reuses the Clang selected for the simulation boundary above.
    add_test(
        NAME lua_numeric_boundary_project
        COMMAND
            "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/check_lua_numeric_boundary.py"
            --root "${PROJECT_SOURCE_DIR}"
            --clang "${_eawr_sim_boundary_clangxx}"
            --jobs 4
            ${_eawr_lua_boundary_cache_args}
    )
    add_test(
        NAME lua_numeric_boundary_fixtures
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_lua_numeric_boundary.py"
            --root "${PROJECT_SOURCE_DIR}"
            --clang "${_eawr_sim_boundary_clangxx}"
    )
    set_tests_properties(lua_numeric_boundary_project PROPERTIES PROCESSORS 4)
    set_tests_properties(lua_numeric_boundary_project lua_numeric_boundary_fixtures
        PROPERTIES LABELS "compiler-test")
    if(_eawr_clang_toolset_env)
        set_tests_properties(
            lua_numeric_boundary_project lua_numeric_boundary_fixtures
            PROPERTIES ENVIRONMENT "${_eawr_clang_toolset_env}")
    endif()
endif()

# Tier labels (cmake/EawrTestTiers.cmake).
add_test(NAME headless_missing_replay_contract
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_cli.py"
            --program "$<TARGET_FILE:sim_headless>")

# sim_headless --degradation-out end to end (the degradation ledger's headless summary, success and failure exits).
add_test(NAME headless_degradation_out_contract
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_degradation_out.py"
            --program "$<TARGET_FILE:sim_headless>")

# #793: sim_headless acts on the catalog load health (a failed hardpoint include or registry fails the run, a missing include warns).
add_test(NAME headless_catalog_health
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_catalog_health.py"
            --program "$<TARGET_FILE:sim_headless>")

add_executable(core_perf_diag_frame_tests perf_diag_frame_tests.cpp)
target_link_libraries(core_perf_diag_frame_tests PRIVATE eawr::core Threads::Threads)
target_compile_features(core_perf_diag_frame_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_perf_diag_frame_tests)
add_test(NAME core_perf_diag_frame_contracts COMMAND core_perf_diag_frame_tests)

add_executable(core_perf_diag_hub_tests perf_diag_hub_tests.cpp)
target_link_libraries(core_perf_diag_hub_tests PRIVATE eawr::core Threads::Threads)
target_compile_features(core_perf_diag_hub_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(core_perf_diag_hub_tests)
add_test(NAME core_perf_diag_hub_contracts COMMAND core_perf_diag_hub_tests)

eawr_label_tests()

if(EAWR_RANDOM_TIES)
    add_executable(random_ties_probe random_ties_probe.cpp)
    eawr_target_project_warnings(random_ties_probe)
    add_test(NAME random_sort_ties COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/test_random_ties.py" "$<TARGET_FILE:random_ties_probe>")
endif()
