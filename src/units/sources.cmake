# Shared translation units for the root libraries and the viewer.
# Paths are absolute so both projects can include this list directly.

set(EAWR_UNITS_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/domain_tags.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/galactic_types.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/land_companies.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/land_surface.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/revised_fixes.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/script_type_names.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/simulation_model.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_abilities.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_combat.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_durability.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_identity.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_motion.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_priority.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_support.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_tables.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_tables_decode.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_tables_decode_crew.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_tables_land.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_tables_profiles.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_tables_abilities_nested.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_tables_abilities_special.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/unit_tables_abilities_bonuses.cpp"
)
