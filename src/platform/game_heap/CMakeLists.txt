# The allocator behind `new` and `delete` (include/eawr/platform/game_heap.hpp). The root build and the viewer's own build
# both add this folder. mimalloc is linked on Windows only: on Linux and macOS the C++ runtime is a shared library, and a
# block taken inside it and freed here (or the other way round) would meet two allocators.
#
# EAWR_GAME_HEAP_DEFAULT is what a process uses without EAWR_GAME_HEAP in its environment. A public preview or release
# starts with the system heap; development builds and private kits (label <version>-preview.<p>.kit.<n>) start with mimalloc, so our
# tests and replay checks run what a kit runs.
set(EAWR_GAME_HEAP_DEFAULT "" CACHE STRING "Default allocator of new/delete on Windows: system, mimalloc, or empty for the rule by kit label")
if(EAWR_GAME_HEAP_DEFAULT STREQUAL "")
    if("${EAWR_KIT_LABEL}" STREQUAL "" OR "${EAWR_KIT_LABEL}" MATCHES "[.-]kit\\.[0-9]+$")
        set(EAWR_GAME_HEAP_DEFAULT mimalloc)
    else()
        set(EAWR_GAME_HEAP_DEFAULT system)
    endif()
endif()
if(NOT EAWR_GAME_HEAP_DEFAULT MATCHES "^(system|mimalloc)$")
    message(FATAL_ERROR "EAWR_GAME_HEAP_DEFAULT is '${EAWR_GAME_HEAP_DEFAULT}': use system or mimalloc")
endif()

add_library(eawr_game_heap STATIC game_heap.cpp)
target_compile_features(eawr_game_heap PUBLIC cxx_std_20)
target_include_directories(eawr_game_heap PUBLIC "${CMAKE_CURRENT_LIST_DIR}/../../../include")
set_target_properties(eawr_game_heap PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(COMMAND eawr_target_project_warnings)
    eawr_target_project_warnings(eawr_game_heap)
endif()

if(WIN32)
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../../third_party/mimalloc" "${CMAKE_CURRENT_BINARY_DIR}/mimalloc")
    target_link_libraries(eawr_game_heap PRIVATE eawr_mimalloc)
    if(EAWR_GAME_HEAP_DEFAULT STREQUAL "mimalloc")
        set(EAWR_GAME_HEAP_DEFAULT_VALUE 1)
    else()
        set(EAWR_GAME_HEAP_DEFAULT_VALUE 0)
    endif()
    target_compile_definitions(eawr_game_heap PRIVATE EAWR_GAME_HEAP_MIMALLOC=1
        EAWR_GAME_HEAP_DEFAULT_MIMALLOC=${EAWR_GAME_HEAP_DEFAULT_VALUE})
endif()
