# Load-check report grouping: plain code, on every platform.
add_executable(loadcheck_tests loadcheck_tests.cpp "${PROJECT_SOURCE_DIR}/apps/mods_loadcheck/report.cpp")
target_include_directories(loadcheck_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/mods_loadcheck")
target_link_libraries(loadcheck_tests PRIVATE eawr::core)
eawr_target_project_warnings(loadcheck_tests)
add_test(NAME loadcheck_units COMMAND loadcheck_tests)
# Contract tests of eawr_mods_service (docs/mods-service-protocol.md): every implemented method and error code,
# the line limit, the exit on a closed stdin, the GUI subsystem, and the committed transcripts.
# The settings edit that starts over when another process wrote the file (#5472): portable, on every system.
add_executable(mods_service_file_edit_tests file_edit_tests.cpp "${PROJECT_SOURCE_DIR}/apps/mods_service/src/file_edit.cpp"
    "${PROJECT_SOURCE_DIR}/src/platform/ui_files.cpp")
target_include_directories(mods_service_file_edit_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/mods_service/src" "${PROJECT_SOURCE_DIR}/include")
target_compile_features(mods_service_file_edit_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(mods_service_file_edit_tests)
add_test(NAME mods_service_file_edit COMMAND mods_service_file_edit_tests)
# On POSIX: the helper-process layer (posix_child.cpp, #9568); the contract scripts below drive the Windows service.
if(NOT WIN32)
    find_package(Threads REQUIRED)
    add_executable(mods_service_posix_child_tests posix_child_tests.cpp "${PROJECT_SOURCE_DIR}/apps/mods_service/src/posix_child.cpp")
    target_include_directories(mods_service_posix_child_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/mods_service/src")
    target_link_libraries(mods_service_posix_child_tests PRIVATE Threads::Threads)
    target_compile_features(mods_service_posix_child_tests PRIVATE cxx_std_20)
    eawr_target_project_warnings(mods_service_posix_child_tests)
    add_test(NAME mods_service_posix_child COMMAND mods_service_posix_child_tests)
    set_tests_properties(mods_service_posix_child PROPERTIES TIMEOUT 60)
    add_test(NAME loadcheck_records_posix COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/records_posix_contract.py"
        "$<TARGET_FILE:eawr_loadcheck>")
    set_tests_properties(loadcheck_records_posix PROPERTIES TIMEOUT 120)
    eawr_label_tests()
    return()
endif()
add_test(NAME mods_service_contract
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/mods_service_contract.py"
            # Every program the script runs is named here: a slim cross package holds only what the registration names.
            "$<TARGET_FILE:eawr_mods_service>" "$<TARGET_FILE:fake_loadcheck>")
set_tests_properties(mods_service_contract PROPERTIES TIMEOUT 300)
add_executable(digest_pause_tests digest_pause_tests.cpp "${PROJECT_SOURCE_DIR}/apps/mods_service/src/digest_pause.cpp")
target_include_directories(digest_pause_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/mods_service/src")
target_link_libraries(digest_pause_tests PRIVATE eawr::mods)
eawr_target_project_warnings(digest_pause_tests)
add_test(NAME digest_pause_units COMMAND digest_pause_tests)
add_executable(fake_loadcheck WIN32 fake_loadcheck.cpp)
target_link_libraries(fake_loadcheck PRIVATE shell32 eawr::mods)
eawr_target_project_warnings(fake_loadcheck)
add_test(NAME loadcheck_contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/loadcheck_contract.py"
    "$<TARGET_FILE:eawr_mods_service>" "$<TARGET_FILE:fake_loadcheck>" "$<TARGET_FILE:eawr_loadcheck>")
set_tests_properties(loadcheck_contract PROPERTIES TIMEOUT 300)


add_test(NAME files_page_contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/files_page_contract.py"
    "$<TARGET_FILE:eawr_mods_service>" "$<TARGET_FILE:fake_loadcheck>" "$<TARGET_FILE:eawr_loadcheck>")
set_tests_properties(files_page_contract PROPERTIES TIMEOUT 300)

add_test(NAME conflicts_contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/conflicts_contract.py"
    "$<TARGET_FILE:eawr_mods_service>" "$<TARGET_FILE:eawr_loadcheck>")
set_tests_properties(conflicts_contract PROPERTIES TIMEOUT 300)

add_test(NAME gamedata_contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/gamedata_contract.py"
    "$<TARGET_FILE:eawr_mods_service>" "$<TARGET_FILE:eawr_loadcheck>")
set_tests_properties(gamedata_contract PROPERTIES TIMEOUT 120)

add_test(NAME patches_contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/patches_contract.py"
    "$<TARGET_FILE:eawr_mods_service>" "$<TARGET_FILE:eawr_loadcheck>")
set_tests_properties(patches_contract PROPERTIES TIMEOUT 120)

add_test(NAME load_notes_contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/load_notes_contract.py"
    "$<TARGET_FILE:eawr_loadcheck>" "$<TARGET_FILE:eawr_mods_service>")
set_tests_properties(load_notes_contract PROPERTIES TIMEOUT 120)

eawr_label_tests()
