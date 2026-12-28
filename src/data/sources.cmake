# Shared translation units for the root libraries and the viewer.
# Paths are absolute so both projects can include this list directly.

set(EAWR_DATA_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/game_data_rules.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/record_index.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/retail_values.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/tag_trace.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/xml.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/xml_merge.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/xml_override.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/xml_read_ahead.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/xml_registry.cpp"
)
