# An installed mod whose start script places every faction's units and buildings in one step (thousands of script calls). Its table
# gives ships and ground forces to four factions and buildings to three of them.
foreach(side IN ITEMS UNSC Innies Covenant Swords)
    set(start_case "galactic_halo_starting_forces_${side}")
    add_test(NAME "${start_case}"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/mod_starting_forces_check.py"
            --program "$<TARGET_FILE:sim_headless>" --mod-id 3460641869
            --campaign "Sandbox_Halo_Evolved_${side}" --factions 4 --builders 3
            --out "${CMAKE_CURRENT_BINARY_DIR}/${start_case}")
    set_tests_properties("${start_case}" PROPERTIES LABELS "mod-data" SKIP_RETURN_CODE 77 TIMEOUT 900)
endforeach()
