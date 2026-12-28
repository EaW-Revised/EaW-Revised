# Shared translation units for the root libraries and the viewer.
# Paths are absolute so both projects can include this list directly.

set(EAWR_ASSETS_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/shader_source.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/effect_file.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/effect_reader.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/effect_program.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/effect_version.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/loose_icons.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/animation.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/asset_degrade.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/asset_name_resolver.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/map.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/map_decode.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/map_references.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/map_rules.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/mega_texture.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/model.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/model_facts.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/model_shaders.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/texture.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/texture_chain.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/texture_codecs.cpp"
)
