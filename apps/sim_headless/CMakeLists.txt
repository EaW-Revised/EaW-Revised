add_executable(sim_headless main.cpp cli_console.cpp cli_retired_ai.cpp cli_options.cpp cli_replay.cpp cli_skirmish.cpp replay_check.cpp cli_report.cpp cli_galactic.cpp cli_galactic_install.cpp
    cli_galactic_save_loop.cpp
    calibration.cpp scenario.cpp scenario_build.cpp scenario_run.cpp scenario_report.cpp)
target_link_libraries(sim_headless PRIVATE eawr::mods eawr::skirmish eawr::sim eawr::campaign eawr::platform_live_ai eawr::platform_net eawr::presentation)
target_compile_features(sim_headless PRIVATE cxx_std_20)
target_compile_definitions(sim_headless PRIVATE EAWR_CONSOLE_VERSION="${PROJECT_VERSION}")
eawr_target_project_warnings(sim_headless)
if(WIN32)
    # The same allocator as the viewer, so a replay check covers it. Elsewhere the C++ runtime's own new and delete stay.
    target_sources(sim_headless PRIVATE game_heap_operators.cpp)
    target_link_libraries(sim_headless PRIVATE eawr_game_heap)
endif()
