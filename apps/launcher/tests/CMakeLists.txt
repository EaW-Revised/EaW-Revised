# Launcher tests (#3962): the core against fixtures, and EAWR.exe against a fake Godot. On Linux: the POSIX layer and
# the Linux discovery (linux_launcher_tests.cpp, on macOS too); the Windows tests use Windows file locks, processes and
# dialogs.
if(NOT WIN32)
    add_executable(linux_launcher_tests linux_launcher_tests.cpp error_report_cases.cpp)
    target_link_libraries(linux_launcher_tests PRIVATE eawr_launcher_core)
    eawr_target_project_warnings(linux_launcher_tests)
    add_test(NAME launcher_linux_contracts COMMAND linux_launcher_tests)
    add_executable(edition_install_tests edition_install_tests.cpp)
    target_link_libraries(edition_install_tests PRIVATE eawr_launcher_core)
    eawr_target_project_warnings(edition_install_tests)
    add_test(NAME launcher_editions_contracts COMMAND edition_install_tests)
    add_test(NAME launcher_linux_self_check_entry COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/linux_self_check_entry.py" "$<TARGET_FILE:eawr_launcher>")
    set_tests_properties(launcher_linux_self_check_entry PROPERTIES TIMEOUT 120)
    if(NOT APPLE)
        add_test(NAME launcher_linux_wayland_present COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/linux_wayland_present.py" "$<TARGET_FILE:eawr_launcher>")
        set_tests_properties(launcher_linux_wayland_present PROPERTIES TIMEOUT 120)
    endif()
    set_tests_properties(launcher_linux_contracts PROPERTIES TIMEOUT 120)
    eawr_label_tests()
    return()
endif()
set(EAWR_LAUNCHER_RUNTIME "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(edition_install_tests edition_install_tests.cpp)
target_link_libraries(edition_install_tests PRIVATE eawr_launcher_core)
set_target_properties(edition_install_tests PROPERTIES MSVC_RUNTIME_LIBRARY "${EAWR_LAUNCHER_RUNTIME}")
eawr_target_project_warnings(edition_install_tests)
add_test(NAME launcher_editions_contracts COMMAND edition_install_tests)

# The Steam library path check is shared with the viewer (src/platform/steam_library_path.cpp).
add_executable(launcher_tests launcher_tests.cpp error_report_cases.cpp "${PROJECT_SOURCE_DIR}/src/platform/steam_library_path.cpp")
target_link_libraries(launcher_tests PRIVATE eawr_launcher_core)
set_target_properties(launcher_tests PROPERTIES MSVC_RUNTIME_LIBRARY "${EAWR_LAUNCHER_RUNTIME}")
eawr_target_project_warnings(launcher_tests)
# Soak (opt-in, release-time): 8 launchers take over one stale claim at once, 100 rounds (half under CPU load,
# claim threads at below-normal priority), exactly one winner each time; takes about 400 s. Not in the default test
# set (the quick 8-thread variant, inside launcher_core_contracts, is). To run it:
#   cmake -DEAWR_RUN_SOAK=ON ... && ctest -L soak        (or: launcher_tests --soak <rounds>)
option(EAWR_RUN_SOAK "Register long soak tests (label soak)" OFF)
if(EAWR_RUN_SOAK)
    add_test(NAME launcher_takeover_soak COMMAND launcher_tests --soak 100)
    set_tests_properties(launcher_takeover_soak PROPERTIES TIMEOUT 600 LABELS soak)
endif()
add_test(NAME launcher_core_contracts COMMAND launcher_tests "${PROJECT_SOURCE_DIR}/apps/viewer/project/project.godot")

# Console-subsystem on purpose (see the file header).
add_executable(launcher_fake_godot fake_godot.cpp)
target_link_libraries(launcher_fake_godot PRIVATE eawr_launcher_core)
set_target_properties(launcher_fake_godot PROPERTIES MSVC_RUNTIME_LIBRARY "${EAWR_LAUNCHER_RUNTIME}")
eawr_target_project_warnings(launcher_fake_godot)

add_test(NAME launcher_smoke
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/launcher_smoke.py"
            "$<TARGET_FILE:eawr_launcher>" "$<TARGET_FILE:launcher_fake_godot>"
            "${PROJECT_SOURCE_DIR}/apps/viewer/project/project.godot")
set_tests_properties(launcher_smoke PROPERTIES TIMEOUT 300)




# The real dialogs, clicked on a private desktop (nothing reaches a screen). Skips (77) when the host
# cannot create one.



add_executable(mods_start_shortcut_tests mods_start_shortcut_tests.cpp)
target_link_libraries(mods_start_shortcut_tests PRIVATE eawr_launcher_core)
set_target_properties(mods_start_shortcut_tests PROPERTIES MSVC_RUNTIME_LIBRARY "${EAWR_LAUNCHER_RUNTIME}")
eawr_target_project_warnings(mods_start_shortcut_tests)
add_test(NAME mods_start_shortcut_contracts COMMAND mods_start_shortcut_tests)
set_tests_properties(mods_start_shortcut_contracts PROPERTIES TIMEOUT 120)

add_test(NAME mods_start_smoke
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/mods_start_smoke.py"
            "$<TARGET_FILE:eawr_mods_start>" "$<TARGET_FILE:launcher_fake_godot>")
set_tests_properties(mods_start_smoke PROPERTIES TIMEOUT 120)

add_test(NAME steam_start_smoke
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/steam_start_smoke.py"
            "$<TARGET_FILE:eawr_steam_start>" "$<TARGET_FILE:launcher_fake_godot>")
set_tests_properties(steam_start_smoke PROPERTIES TIMEOUT 120)

eawr_label_tests()
