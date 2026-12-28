# Shared translation units for the root libraries and the viewer.
# Paths are absolute so both projects can include this list directly.
# ROOT_ONLY lists preserve the root build's existing additional units.

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/EawrBuildIdentity.cmake")

set(EAWR_CORE_SOURCES
    "${EAWR_BUILD_IDENTITY_CPP}"
    "${CMAKE_CURRENT_LIST_DIR}/../platform/derived_store.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/degradation_ledger.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/diagnostic.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/heap_compaction.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/host_probe.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/load_note.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/load_profile_io.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/perf_diag_feed_writer.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/perf_diag_thread_cpu.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/perf_diag_threads.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/json_text.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/script_profile.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/sha256.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/text.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/text_bounds.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/trace_file.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/verified_folder.cpp"
)

set(EAWR_CORE_ROOT_ONLY_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/warning_probe.cpp"
)
