# Shared translation units for the root libraries and the viewer.
# Paths are absolute so both projects can include this list directly.

set(EAWR_BATTLE_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/arrival_plan.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/faction_names.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/start.cpp"
)
