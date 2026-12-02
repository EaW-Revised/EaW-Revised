# The installed mod's three human campaign entries keep the ordinary live AI on.
foreach(side IN ITEMS Tauri Goauld Wraith)
    set(idle_case "galactic_stargate_idle_victory_${side}")
    add_test(NAME "${idle_case}"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/mod_idle_victory_check.py"
            --program "$<TARGET_FILE:sim_headless>" --mod-id 1145741406
            --campaign "Sandbox_Large_Stargate_Universe_${side}" --ticks 9000 --seed 0
            --out "${CMAKE_CURRENT_BINARY_DIR}/${idle_case}")
    set_tests_properties("${idle_case}" PROPERTIES LABELS "mod-data" SKIP_RETURN_CODE 77 TIMEOUT 1800)
endforeach()
