# EAWR.exe (Windows) and eawr (Linux, macOS): the quiet first-run launcher of the player package (#3962). It finds the
# player's Forces of Corruption install and starts the bundled Godot runtime (the game, or Revised Launcher with
# --mods). EAWR.exe stands alone on purpose: no EAWR library, the C++ runtime linked statically and only system DLLs
# imported, so a clean PC needs no redistributable.

# The Steam text formats and path helpers are shared with the mod core (src/mods/steam).
include("${PROJECT_SOURCE_DIR}/src/mods/sources.cmake")
set(EAWR_LAUNCHER_PORTABLE_SOURCES
    src/engine_home.cpp
    src/error_report.cpp
    src/install_discovery.cpp
    src/instance.cpp
    src/launch_plan.cpp
    src/launcher_flow.cpp
    src/launcher_state.cpp
    "${PROJECT_SOURCE_DIR}/src/core/sha256.cpp"
    "${PROJECT_SOURCE_DIR}/src/mods/game_layout.cpp"
    ${EAWR_MODS_STEAM_SOURCES}
)

# The version an error dialog's details name: the kit label of a kit, else the release version.
set(EAWR_LAUNCHER_VERSION "${PROJECT_VERSION}")
if(NOT "${EAWR_KIT_LABEL}" STREQUAL "")
    set(EAWR_LAUNCHER_VERSION "${EAWR_KIT_LABEL}")
endif()
set_source_files_properties(src/error_report.cpp PROPERTIES COMPILE_DEFINITIONS "EAWR_LAUNCHER_VERSION=\"${EAWR_LAUNCHER_VERSION}\"")

if(NOT WIN32)
    # eawr: the Linux and macOS launcher of the player package (the same flow as EAWR.exe, src/posix_platform.cpp for the
    # processes and Steam folders under the home folder, linux_os.cpp or macos_os.cpp for what differs between the two).
    add_library(eawr_launcher_core STATIC ${EAWR_LAUNCHER_PORTABLE_SOURCES} src/posix_platform.cpp
        $<IF:$<PLATFORM_ID:Darwin>,src/macos_os.cpp,src/linux_os.cpp>)
    target_include_directories(eawr_launcher_core PUBLIC src "${PROJECT_SOURCE_DIR}/include")
    target_compile_features(eawr_launcher_core PUBLIC cxx_std_20)
    eawr_target_project_warnings(eawr_launcher_core)
    add_executable(eawr_launcher src/linux_main.cpp)
    target_link_libraries(eawr_launcher PRIVATE eawr_launcher_core)
    set_target_properties(eawr_launcher PROPERTIES OUTPUT_NAME eawr)
    eawr_target_project_warnings(eawr_launcher)
    return()
endif()

# EAWR.exe compiles the shared Steam sources itself rather than linking eawr_mods: an OBJECT or STATIC library carries
# one C runtime choice, and the launcher needs the static one while every other EAWR target uses the DLL runtime.
enable_language(RC)
set(EAWR_LAUNCHER_CORE_SOURCES
    ${EAWR_LAUNCHER_PORTABLE_SOURCES}
    src/helper_role.cpp
    src/win_process.cpp
    src/win_watchdog.cpp
    src/win_registry.cpp
    src/win_ui.cpp
)

# Static CRT: nothing from the Visual C++ redistributable is imported (tests/launcher_smoke.py checks).
set(EAWR_LAUNCHER_RUNTIME "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_library(eawr_launcher_core STATIC ${EAWR_LAUNCHER_CORE_SOURCES})
# Headers only from include/: the moved Steam parsers (include/eawr/mods/steam).
target_include_directories(eawr_launcher_core PUBLIC src "${PROJECT_SOURCE_DIR}/include")
target_compile_features(eawr_launcher_core PUBLIC cxx_std_20)
target_compile_definitions(eawr_launcher_core PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(eawr_launcher_core PUBLIC advapi32 ole32 shell32 user32 uuid)
set_target_properties(eawr_launcher_core PROPERTIES MSVC_RUNTIME_LIBRARY "${EAWR_LAUNCHER_RUNTIME}")
eawr_target_project_warnings(eawr_launcher_core)

# The version resources are generated from the release version (config/release-version.json, through PROJECT_VERSION),
# so a launcher exe never reports another version than the build it ships in; both version texts carry the kit or preview
# suffix (EAWR_LAUNCHER_VERSION), which finish_kit.py checks for the product version. The rc files include the generated
# manifest by name from their own (generated) directory.
# The fourth Windows field is the hotfix number (0.3.14.1), 0 for a three-part version.
set(EAWR_VERSION_HOTFIX "${PROJECT_VERSION_TWEAK}")
if(EAWR_VERSION_HOTFIX STREQUAL "")
    set(EAWR_VERSION_HOTFIX 0)
endif()
set(EAWR_VERSION_COMMA "${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},${EAWR_VERSION_HOTFIX}")
set(EAWR_VERSION_DOTTED "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}.${PROJECT_VERSION_PATCH}.${EAWR_VERSION_HOTFIX}")
set(EAWR_LAUNCHER_RESOURCE_DIR "${CMAKE_CURRENT_BINARY_DIR}/resources")
# The Revised logo (owner art, 12-01): the application icon of EAWR.exe and Revised Launcher.exe. The same file is the Revised
# layer's revised.ico (tools/install_selection_advisor.py REPO_LAYER_FILES), so swapping the art there changes both.
get_filename_component(EAWR_REVISED_ICON "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/revised_icon/revised.ico" ABSOLUTE)
configure_file(src/eawr_launcher.manifest.in "${EAWR_LAUNCHER_RESOURCE_DIR}/eawr_launcher.manifest" @ONLY)
configure_file(src/eawr_launcher.rc.in "${EAWR_LAUNCHER_RESOURCE_DIR}/eawr_launcher.rc" @ONLY)
configure_file(src/mods_start.rc.in "${EAWR_LAUNCHER_RESOURCE_DIR}/mods_start.rc" @ONLY)

# The helper role of EAWR.exe for shaders and films (docs/behaviour/shader-helper.md, SHP-10). Compiled here once more for the same
# reason as the Steam sources: the launcher has the static C runtime. Its record names the identity that the game has too.
include("${PROJECT_SOURCE_DIR}/cmake/EawrBuildIdentity.cmake")
set_source_files_properties(src/helper_role_run.cpp PROPERTIES COMPILE_DEFINITIONS "EAWR_LAUNCHER_BUILD=\"${EAWR_BUILD_VALUE}\"")
add_library(eawr_launcher_helper_role STATIC
    src/helper_role_run.cpp
    "${PROJECT_SOURCE_DIR}/apps/viewer/bink_helper/serve.cpp"
    "${PROJECT_SOURCE_DIR}/apps/viewer/shader_helper/serve.cpp"
    "${PROJECT_SOURCE_DIR}/src/presentation/godot/ui/bink_movie.cpp"
    "${PROJECT_SOURCE_DIR}/src/presentation/shader_runtime.cpp"
    "${PROJECT_SOURCE_DIR}/src/presentation/shader_stage/session.cpp"
    "${PROJECT_SOURCE_DIR}/src/presentation/shader_stage/registers.cpp"
    "${PROJECT_SOURCE_DIR}/src/presentation/shader_stage/scan.cpp"
    "${PROJECT_SOURCE_DIR}/src/presentation/shader_stage/translate.cpp"
    "${PROJECT_SOURCE_DIR}/src/presentation/shader_stage/reflection.cpp"
    "${PROJECT_SOURCE_DIR}/src/presentation/shader_stage/wire.cpp"
    "${PROJECT_SOURCE_DIR}/src/presentation/shader_stage/helper_protocol.cpp"
    "${PROJECT_SOURCE_DIR}/src/assets/effect_program.cpp"
    "${PROJECT_SOURCE_DIR}/src/core/json_text.cpp"
)
target_link_libraries(eawr_launcher_helper_role PRIVATE eawr_launcher_core)
set_target_properties(eawr_launcher_helper_role PROPERTIES MSVC_RUNTIME_LIBRARY "${EAWR_LAUNCHER_RUNTIME}")
eawr_target_project_warnings(eawr_launcher_helper_role)

add_executable(eawr_launcher WIN32 src/win_main.cpp "${EAWR_LAUNCHER_RESOURCE_DIR}/eawr_launcher.rc")
target_link_libraries(eawr_launcher PRIVATE eawr_launcher_helper_role eawr_launcher_core)
set_target_properties(eawr_launcher PROPERTIES OUTPUT_NAME EAWR MSVC_RUNTIME_LIBRARY "${EAWR_LAUNCHER_RUNTIME}")
set_source_files_properties("${EAWR_LAUNCHER_RESOURCE_DIR}/eawr_launcher.rc" PROPERTIES OBJECT_DEPENDS
    "${EAWR_LAUNCHER_RESOURCE_DIR}/eawr_launcher.manifest;${EAWR_REVISED_ICON}")
if(MSVC)
    # The manifest (asInvoker, common controls 6, per-monitor DPI) is a resource of eawr_launcher.rc.
    target_link_options(eawr_launcher PRIVATE /MANIFEST:NO)
    # The helper role needs kernel32 only. What the launcher needs besides is loaded at its first use, so the role never has it.
    # All of them are system libraries that Windows takes from its own folder whatever lies beside the program (KnownDLLs).
    foreach(library IN ITEMS advapi32 ole32 shell32 user32)
        target_link_options(eawr_launcher PRIVATE "/DELAYLOAD:${library}.dll")
    endforeach()
    target_link_libraries(eawr_launcher PRIVATE delayimp)
endif()
eawr_target_project_warnings(eawr_launcher)

# Portable manager entry point: GUI subsystem, static CRT, Windows system libraries only.
add_executable(eawr_mods_start WIN32 src/mods_start.cpp "${EAWR_LAUNCHER_RESOURCE_DIR}/mods_start.rc")
target_link_libraries(eawr_mods_start PRIVATE eawr_launcher_core)
set_target_properties(eawr_mods_start PROPERTIES OUTPUT_NAME "Revised Launcher" MSVC_RUNTIME_LIBRARY "${EAWR_LAUNCHER_RUNTIME}")
set_source_files_properties("${EAWR_LAUNCHER_RESOURCE_DIR}/mods_start.rc" PROPERTIES OBJECT_DEPENDS
    "${EAWR_LAUNCHER_RESOURCE_DIR}/eawr_launcher.manifest;${EAWR_REVISED_ICON}")
if(MSVC)
    target_link_options(eawr_mods_start PRIVATE /MANIFEST:NO)
endif()
eawr_target_project_warnings(eawr_mods_start)

# The opt-in stand-in for the game's Forces of Corruption entry (Steam launch, src/steam_start.cpp). The Windows player kit
# ships it as eawr_steam_start.exe beside EAWR.exe (tools/release/package_release.py, signed like the other kit exes); Revised
# Launcher shows "Start EAWR from Steam" only when the kit holds it. It has no symbol-retention row above on purpose: no
# private PDB is kept for it.
add_executable(eawr_steam_start WIN32 src/steam_start.cpp)
target_link_libraries(eawr_steam_start PRIVATE eawr_launcher_core)
set_target_properties(eawr_steam_start PROPERTIES MSVC_RUNTIME_LIBRARY "${EAWR_LAUNCHER_RUNTIME}")
eawr_target_project_warnings(eawr_steam_start)
# The kit builds name only eawr_mods_start (the command line of the old Windows route has no room for another target), so building
# the Revised Launcher stub builds the stand-in beside it.
add_dependencies(eawr_mods_start eawr_steam_start)
