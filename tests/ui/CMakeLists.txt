add_executable(ui_data_tests main.cpp text_database_tests.cpp dialog_catalog_tests.cpp
    dialog_catalog_fixture.cpp
    dialog_script_tests.cpp
    dialog_skin_tests.cpp
    dialog_corpus_tests.cpp command_bar_tests.cpp shell_anchor_tests.cpp movie_tests.cpp)
target_link_libraries(ui_data_tests PRIVATE eawr::ui_data)
target_compile_features(ui_data_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_data_tests)
add_test(NAME ui_data_contracts COMMAND ui_data_tests)

add_executable(ui_model_tests model_main.cpp layout_tests.cpp font_tests.cpp hud_tests.cpp hud_shell_tests.cpp hud_shell_animation_tests.cpp theme_tests.cpp story_summary_tests.cpp text_crawl_tests.cpp project_hud_tests.cpp options_hub_tests.cpp)
target_link_libraries(ui_model_tests PRIVATE eawr::ui_model)
target_compile_features(ui_model_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_model_tests)
add_test(NAME ui_model_contracts COMMAND ui_model_tests)

# UI-07 (#304): the command sink (UI-C1, UI-C2) against a tactical session at 1/2/4
# workers, and the input routing policy (UI-I1, UI-I3).
find_package(Threads REQUIRED)
add_executable(ui_bink_worker_tests bink_worker_tests.cpp ../../src/presentation/godot/ui/bink_movie.cpp)
target_link_libraries(ui_bink_worker_tests PRIVATE Threads::Threads)
target_compile_features(ui_bink_worker_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_bink_worker_tests)
add_test(NAME ui_bink_worker_contracts COMMAND ui_bink_worker_tests)
if(WIN32)
    add_executable(ui_bink_fake_child bink_fake_child.cpp)
    target_compile_features(ui_bink_fake_child PRIVATE cxx_std_20)
    target_link_libraries(ui_bink_fake_child PRIVATE eawr::presentation)
    eawr_target_project_warnings(ui_bink_fake_child)
    add_executable(ui_bink_child_tests bink_child_tests.cpp ../../src/presentation/godot/ui/bink_movie.cpp ../../apps/viewer/src/bink_child.cpp)
    target_include_directories(ui_bink_child_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/presentation/godot")
    target_compile_features(ui_bink_child_tests PRIVATE cxx_std_20)
    target_link_libraries(ui_bink_child_tests PRIVATE eawr::presentation Threads::Threads)
    eawr_target_project_warnings(ui_bink_child_tests)
    add_test(NAME ui_bink_child_contracts COMMAND ui_bink_child_tests "$<TARGET_FILE:ui_bink_fake_child>" "${CMAKE_CURRENT_BINARY_DIR}/bink-child-test")
    add_test(NAME ui_bink_child_role COMMAND ui_bink_child_tests "$<TARGET_FILE:ui_bink_fake_child>" "${CMAKE_CURRENT_BINARY_DIR}/bink-child-role" role)
endif()
# HMV-01 to HMV-03: the movie decoder library. The contracts use stand-in libraries; the real one is an optional package
# (third_party/ffmpeg/README.md) in EAWR_MOVIE_DECODER_TEST_PACKAGE, else out/ffmpeg/test-package.
set(EAWR_MOVIE_FAKES "")
foreach(variant fake other_interface incomplete)
    set(target ui_movie_library_${variant})
    add_library(${target} MODULE movie_fake_library.cpp)
    target_compile_features(${target} PRIVATE cxx_std_20)
    eawr_target_project_warnings(${target})
    set_target_properties(${target} PROPERTIES OUTPUT_NAME eawr_movie CXX_VISIBILITY_PRESET hidden
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/movie-library/${variant}/$<CONFIG>")
    if(APPLE)
        set_target_properties(${target} PROPERTIES SUFFIX ".dylib")
    endif()
    list(APPEND EAWR_MOVIE_FAKES "$<TARGET_FILE:${target}>")
endforeach()
target_compile_definitions(ui_movie_library_other_interface PRIVATE EAWR_FAKE_OTHER_INTERFACE=1)
target_compile_definitions(ui_movie_library_incomplete PRIVATE EAWR_FAKE_INCOMPLETE=1)
add_executable(ui_movie_library_tests movie_library_tests.cpp ../../apps/viewer/src/movie_library.cpp
    ../../src/presentation/godot/ui/bink_movie.cpp ../../src/presentation/godot/ui/movie_convert.cpp)
target_include_directories(ui_movie_library_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/presentation/godot")
target_compile_features(ui_movie_library_tests PRIVATE cxx_std_20)
target_link_libraries(ui_movie_library_tests PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
eawr_target_project_warnings(ui_movie_library_tests)
add_dependencies(ui_movie_library_tests ui_movie_library_fake ui_movie_library_other_interface ui_movie_library_incomplete)
add_test(NAME ui_movie_library_contracts
    COMMAND ui_movie_library_tests --contracts ${EAWR_MOVIE_FAKES} "${CMAKE_CURRENT_BINARY_DIR}/movie-library/scratch")
add_test(NAME ui_movie_library_package COMMAND ui_movie_library_tests --package "${PROJECT_SOURCE_DIR}/out/ffmpeg/test-package")
set_tests_properties(ui_movie_library_package PROPERTIES SKIP_RETURN_CODE 77)
eawr_add_python_contract(ui_ffmpeg_package_contracts tests.ui.test_ffmpeg_package)
eawr_add_game_data_test(NAME ui_movie_library_game_data
    COMMAND ui_movie_library_tests --game-data "${PROJECT_SOURCE_DIR}/out/ffmpeg/test-package")
add_executable(ui_input_command_tests input_command_tests.cpp)
target_link_libraries(ui_input_command_tests PRIVATE eawr::ui_model eawr::sim eawr::platform Threads::Threads)
target_compile_features(ui_input_command_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_input_command_tests)
add_test(NAME ui_input_command_contracts COMMAND ui_input_command_tests)

# HCB-47: the Death Star switch presenter, its click, and the click's round trip through the sink and the simulation.
add_executable(ui_superweapon_switch_tests superweapon_switch_tests.cpp)
target_link_libraries(ui_superweapon_switch_tests PRIVATE eawr::ui_model eawr::sim eawr::platform Threads::Threads)
target_compile_features(ui_superweapon_switch_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_superweapon_switch_tests)
add_test(NAME ui_superweapon_switch_contracts COMMAND ui_superweapon_switch_tests)

add_executable(ui_superlaser_switch_tests superlaser_switch_tests.cpp)
target_link_libraries(ui_superlaser_switch_tests PRIVATE eawr::ui_model)
target_compile_features(ui_superlaser_switch_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_superlaser_switch_tests)
add_test(NAME ui_superlaser_switch_contracts COMMAND ui_superlaser_switch_tests)

add_executable(ui_tooltip_panel_tests tooltip_panel_tests.cpp)
target_link_libraries(ui_tooltip_panel_tests PRIVATE eawr::ui_model)
target_compile_features(ui_tooltip_panel_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_tooltip_panel_tests)
add_test(NAME ui_tooltip_panel_contracts COMMAND ui_tooltip_panel_tests)

# UI-05 (#191): the font extraction tool on synthetic fonts; the real-executable
# checks run when EAWR_EAW_GAME_ROOT is set.
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
add_test(
    NAME ui_font_extraction
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_extract_eaw_fonts.py"
)

# #237: the user-side HUD movie conversion with stand-in tools; it packs a
# generated clip for real when an FFmpeg with libtheora is on PATH.
add_test(
    NAME ui_movie_conversion
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_convert_hud_movie.py"
)

# #82 P2-19: battle picking, click/box/type/group selection, the tactical overview, and selection
# never reaching the replay.
add_executable(ui_battle_input_tests battle_input_tests.cpp)
target_link_libraries(ui_battle_input_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_battle_input_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_battle_input_tests)
add_test(NAME ui_battle_input_contracts COMMAND ui_battle_input_tests)
# The unit under the pointer: exactly the plain walk's answer, without its work.
add_executable(ui_pick_tests pick_tests.cpp)
target_link_libraries(ui_pick_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_pick_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_pick_tests)
add_test(NAME ui_pick_contracts COMMAND ui_pick_tests)

# #425 P2-20b: the command bar's unit cards (grouping, stacking, bars, borders, card clicks).
add_executable(ui_unit_cards_tests unit_cards_tests.cpp)
target_link_libraries(ui_unit_cards_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_unit_cards_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_unit_cards_tests)
add_test(NAME ui_unit_cards_contracts COMMAND ui_unit_cards_tests)
# #944: the battle hero tray (collection per side, carried heroes, fog, capacity, the automatic highlight).
add_executable(ui_hero_tray_tests hero_tray_tests.cpp)
target_link_libraries(ui_hero_tray_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_hero_tray_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_hero_tray_tests)
add_test(NAME ui_hero_tray_contracts COMMAND ui_hero_tray_tests)
# #530: the command bar's station production (build buttons, build queues, reinforcement pool).
add_executable(ui_production_tests production_tests.cpp)
target_link_libraries(ui_production_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_production_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_production_tests)
add_test(NAME ui_production_contracts COMMAND ui_production_tests)
# GBT-04..GBT-06, GBT-12: the galactic build tray's grouping and row packing (docs/ui/galactic-build-tray.md).
add_executable(ui_build_tray_model_tests build_tray_model_tests.cpp)
target_link_libraries(ui_build_tray_model_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_build_tray_model_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_build_tray_model_tests)
add_test(NAME ui_build_tray_model_contracts COMMAND ui_build_tray_model_tests)
# GBT-03, GBT-06: the tray's screen geometry (panel, entries, headers, dividers) and the bar's omitted count.
add_executable(ui_build_tray_geometry_tests build_tray_geometry_tests.cpp)
target_link_libraries(ui_build_tray_geometry_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_build_tray_geometry_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_build_tray_geometry_tests)
add_test(NAME ui_build_tray_geometry_contracts COMMAND ui_build_tray_geometry_tests)
# GBT-19..GBT-23: the tray's queue strip (stacking, cancel target, slot places, lights, shadow).
add_executable(ui_build_tray_queue_tests build_tray_queue_tests.cpp)
target_link_libraries(ui_build_tray_queue_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_build_tray_queue_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_build_tray_queue_tests)
add_test(NAME ui_build_tray_queue_contracts COMMAND ui_build_tray_queue_tests)
# GBT-11, GBT-12: the tray's two Revised layer files (parsing, validation, the layer rule).
add_executable(ui_build_tray_files_tests build_tray_files_tests.cpp)
target_link_libraries(ui_build_tray_files_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_build_tray_files_tests PRIVATE cxx_std_20)
target_compile_definitions(ui_build_tray_files_tests PRIVATE EAWR_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
eawr_target_project_warnings(ui_build_tray_files_tests)
add_test(NAME ui_build_tray_files_contracts COMMAND ui_build_tray_files_tests)
# GBT-15..GBT-18: the replacing tray's two rows, width rule, riding controls and the bar art cuts.
add_executable(ui_build_tray_body_tests build_tray_body_tests.cpp)
target_link_libraries(ui_build_tray_body_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_build_tray_body_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_build_tray_body_tests)
add_test(NAME ui_build_tray_body_contracts COMMAND ui_build_tray_body_tests)
add_executable(ui_match_chat_window_tests match_chat_window_tests.cpp)
target_link_libraries(ui_match_chat_window_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_match_chat_window_tests PRIVATE cxx_std_20)
target_compile_definitions(ui_match_chat_window_tests PRIVATE EAWR_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
eawr_target_project_warnings(ui_match_chat_window_tests)
add_test(NAME ui_match_chat_window_contracts COMMAND ui_match_chat_window_tests)
# GIB-02, GIB-05..07: the planet income breakdown tooltip's Revised layer file and formatter (#6680).
add_executable(ui_income_breakdown_tests income_breakdown_tests.cpp)
target_link_libraries(ui_income_breakdown_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_income_breakdown_tests PRIVATE cxx_std_20)
target_compile_definitions(ui_income_breakdown_tests PRIVATE EAWR_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
eawr_target_project_warnings(ui_income_breakdown_tests)
add_test(NAME ui_income_breakdown_contracts COMMAND ui_income_breakdown_tests)
# PL-05..PL-08: the selected-ship path line builder.
add_executable(ui_path_lines_tests path_lines_tests.cpp)
target_link_libraries(ui_path_lines_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_path_lines_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_path_lines_tests)
add_test(NAME ui_path_lines_contracts COMMAND ui_path_lines_tests)
add_executable(ui_world_ui_tests world_ui_tests.cpp)
target_link_libraries(ui_world_ui_tests PRIVATE eawr::ui_model)
target_compile_features(ui_world_ui_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_world_ui_tests)
add_test(NAME ui_world_ui_contracts COMMAND ui_world_ui_tests)
# OS-01 to OS-05: occlusion silhouette type tag, game constant, enable matrix and colour selection (legacy #9822).
add_executable(ui_occlusion_silhouette_tests occlusion_silhouette_tests.cpp)
target_link_libraries(ui_occlusion_silhouette_tests PRIVATE eawr::ui_model)
target_compile_features(ui_occlusion_silhouette_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_occlusion_silhouette_tests)
add_test(NAME ui_occlusion_silhouette_contracts COMMAND ui_occlusion_silhouette_tests)
# OS-07 to OS-10: what stands between a unit and the camera opens its silhouette; the ground never does.
add_executable(ui_occlusion_gate_tests occlusion_gate_tests.cpp)
target_link_libraries(ui_occlusion_gate_tests PRIVATE eawr::ui_model)
target_compile_features(ui_occlusion_gate_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_occlusion_gate_tests)
add_test(NAME ui_occlusion_gate_contracts COMMAND ui_occlusion_gate_tests)

# #459: the tactical time panel's model (pause, fast forward, speed steps, the time track).
add_executable(ui_time_controls_tests time_controls_tests.cpp)
target_link_libraries(ui_time_controls_tests PRIVATE eawr::ui_model)
target_compile_features(ui_time_controls_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_time_controls_tests)
add_test(NAME ui_time_controls_contracts COMMAND ui_time_controls_tests)

# Tag audit T7: the space retreat cues, countdown line and colour.
add_executable(ui_retreat_presentation_tests retreat_presentation_tests.cpp)
target_link_libraries(ui_retreat_presentation_tests PRIVATE eawr::ui_model)
target_compile_features(ui_retreat_presentation_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_retreat_presentation_tests)
add_test(NAME ui_retreat_presentation_contracts COMMAND ui_retreat_presentation_tests)

# #848: the battle UI in the tactical overview levels (what hides, the level-change fade).
add_executable(ui_overview_ui_tests overview_ui_tests.cpp)
target_link_libraries(ui_overview_ui_tests PRIVATE eawr::ui_model)
target_compile_features(ui_overview_ui_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_overview_ui_tests)
add_test(NAME ui_overview_ui_contracts COMMAND ui_overview_ui_tests)

# #558: the performance overlay's model (frame times, tick costs, the rolling window, graph columns).
add_executable(ui_perf_stats_tests perf_stats_tests.cpp)
target_link_libraries(ui_perf_stats_tests PRIVATE eawr::ui_model)
target_compile_features(ui_perf_stats_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_perf_stats_tests)
add_test(NAME ui_perf_stats_contracts COMMAND ui_perf_stats_tests)

# Engine guard (owner rule 11-03): the viewer's startup check of Engine.get_version_info().
add_executable(ui_engine_signature_tests engine_signature_tests.cpp)
target_link_libraries(ui_engine_signature_tests PRIVATE eawr::ui_model)
target_compile_features(ui_engine_signature_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_engine_signature_tests)
add_test(NAME ui_engine_signature_contracts COMMAND ui_engine_signature_tests)

add_executable(ui_render_categories_tests render_categories_tests.cpp)
target_link_libraries(ui_render_categories_tests PRIVATE eawr::ui_model)
target_compile_features(ui_render_categories_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_render_categories_tests)
add_test(NAME ui_render_categories_contracts COMMAND ui_render_categories_tests)

# #455: the tactical minimap's model (settings, mapping, blips, the camera guide, the fog layer).
add_executable(ui_minimap_tests minimap_tests.cpp)
target_link_libraries(ui_minimap_tests PRIVATE eawr::ui_model eawr::presentation eawr::sim)
target_compile_features(ui_minimap_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_minimap_tests)
add_test(NAME ui_minimap_contracts COMMAND ui_minimap_tests)

# #454: the command bar's ability buttons (buttons, card marks, clicks, hotkeys).
add_executable(ui_ability_buttons_tests ability_buttons_tests.cpp)
target_link_libraries(ui_ability_buttons_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_ability_buttons_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_ability_buttons_tests)
add_test(NAME ui_ability_buttons_contracts COMMAND ui_ability_buttons_tests)
add_test(NAME land_button_self_destruct COMMAND ui_ability_buttons_tests SELF_DESTRUCT)
add_test(NAME land_button_untargeted_sticky_bomb COMMAND ui_ability_buttons_tests UNTARGETED_STICKY_BOMB)
add_test(NAME land_button_sticky_bomb COMMAND ui_ability_buttons_tests STICKY_BOMB)
add_test(NAME land_button_proximity_mines COMMAND ui_ability_buttons_tests PROXIMITY_MINES)
add_test(NAME land_button_place_remote_bomb COMMAND ui_ability_buttons_tests PLACE_REMOTE_BOMB)
add_test(NAME land_button_detonate_remote_bomb COMMAND ui_ability_buttons_tests DETONATE_REMOTE_BOMB)
add_test(NAME land_button_radioactive_contaminate COMMAND ui_ability_buttons_tests RADIOACTIVE_CONTAMINATE)
add_test(NAME land_button_summon COMMAND ui_ability_buttons_tests SUMMON)
add_test(NAME land_button_deploy_troopers COMMAND ui_ability_buttons_tests DEPLOY_TROOPERS)
add_test(NAME land_button_shield_flare COMMAND ui_ability_buttons_tests SHIELD_FLARE)
add_test(NAME land_button_barrage COMMAND ui_ability_buttons_tests BARRAGE)
add_test(NAME land_button_maximum_firepower COMMAND ui_ability_buttons_tests MAXIMUM_FIREPOWER)
add_test(NAME land_button_missile_shield COMMAND ui_ability_buttons_tests MISSILE_SHIELD)
add_test(NAME land_button_laser_defense COMMAND ui_ability_buttons_tests LASER_DEFENSE)
add_test(NAME land_button_stealth COMMAND ui_ability_buttons_tests STEALTH)
add_test(NAME land_button_force_cloak COMMAND ui_ability_buttons_tests FORCE_CLOAK)
add_test(NAME land_button_power_to_weapons COMMAND ui_ability_buttons_tests POWER_TO_WEAPONS)
add_test(NAME land_button_sprint COMMAND ui_ability_buttons_tests SPRINT)
add_test(NAME land_button_jet_pack COMMAND ui_ability_buttons_tests JET_PACK)
add_test(NAME land_button_rocket_attack COMMAND ui_ability_buttons_tests ROCKET_ATTACK)
add_test(NAME land_button_stim_pack COMMAND ui_ability_buttons_tests STIM_PACK)
add_test(NAME land_button_swap_weapons COMMAND ui_ability_buttons_tests SWAP_WEAPONS)

# The skirmish battle loading screen's model: the content built from the data, the weather and preview
# names, the history wrapping and the honest load progress (docs/behaviour/loading-screen.md).
add_executable(ui_loading_screen_tests loading_screen_tests.cpp)
target_link_libraries(ui_loading_screen_tests PRIVATE eawr::ui_model)
target_compile_features(ui_loading_screen_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_loading_screen_tests)
add_test(NAME ui_loading_screen_contracts COMMAND ui_loading_screen_tests)

# What the startup picture says while a mod's shaders are prepared for the first time.
add_executable(ui_shader_first_run_tests shader_first_run_tests.cpp)
target_link_libraries(ui_shader_first_run_tests PRIVATE eawr::ui_model)
target_compile_features(ui_shader_first_run_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_shader_first_run_tests)
add_test(NAME ui_shader_first_run_contracts COMMAND ui_shader_first_run_tests)

# The front end's navigation and enable-state model: the screen stack, Back and Escape, the
# gadget rules of the three menu dialogs and the fallback for a mod's unknown buttons.
add_executable(ui_front_end_tests front_end_tests.cpp)
target_link_libraries(ui_front_end_tests PRIVATE eawr::ui_model)
target_compile_features(ui_front_end_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_front_end_tests)
add_test(NAME ui_front_end_contracts COMMAND ui_front_end_tests)

# The galactic custom-campaign staging model (MNU-34) and the Continue rule: the listing, the faction
# drop-down, Start's request and the options and difficulty gates.
add_executable(ui_campaign_setup_tests campaign_setup_tests.cpp)
target_link_libraries(ui_campaign_setup_tests PRIVATE eawr::ui_model)
target_compile_features(ui_campaign_setup_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_campaign_setup_tests)
add_test(NAME ui_campaign_setup_contracts COMMAND ui_campaign_setup_tests)

# Message and confirm boxes (MNU-42): the dialog variant from the button count and kind, the button slots and
# the results of a press or Esc.
add_executable(ui_message_box_tests message_box_tests.cpp)
target_link_libraries(ui_message_box_tests PRIVATE eawr::ui_model)
target_compile_features(ui_message_box_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_message_box_tests)
add_test(NAME ui_message_box_contracts COMMAND ui_message_box_tests)

# The LAN screens' model (MNU-26 to MNU-29): the game list's filter and sort, the join checks, the chat limits,
# the staging rows read from the dialog and the start and accept checks.
add_executable(ui_lan_lobby_tests lan_lobby_tests.cpp)
target_link_libraries(ui_lan_lobby_tests PRIVATE eawr::ui_model)
target_compile_features(ui_lan_lobby_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_lan_lobby_tests)
add_test(NAME ui_lan_lobby_contracts COMMAND ui_lan_lobby_tests)

# The Load Game screen's model (MNU-39, MNU-41): replay header summaries, list order, the Load and Delete
# rules and a delete scoped to the replay store.
add_executable(ui_load_game_tests load_game_tests.cpp)
target_link_libraries(ui_load_game_tests PRIVATE eawr::ui_model)
target_compile_features(ui_load_game_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_load_game_tests)
add_test(NAME ui_load_game_contracts COMMAND ui_load_game_tests)

# The Load Game screen's saved-game list (MNU-39, WGS-155/156/161): the rows the viewer's save-directory
# adapter builds from the checkpoint saves, their retail order and columns, and the store's list and delete.
add_executable(ui_saved_games_tests saved_games_tests.cpp ../../apps/viewer/src/saved_games.cpp)
target_compile_definitions(ui_saved_games_tests PRIVATE EAWR_VIEWER_SOURCE_DIR="${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_link_libraries(ui_saved_games_tests PRIVATE eawr::ui_model eawr::checkpoint eawr::platform)
target_compile_features(ui_saved_games_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_saved_games_tests)
add_test(NAME ui_saved_games_contracts COMMAND ui_saved_games_tests)

# The credits roll's model (MNU-07): the Credits_* constants, the text lines, the scroll and the end.
add_executable(ui_credits_tests credits_tests.cpp)
target_link_libraries(ui_credits_tests PRIVATE eawr::ui_model)
target_compile_features(ui_credits_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_credits_tests)
add_test(NAME ui_credits_contracts COMMAND ui_credits_tests)

# The skirmish staging screen's text and start blockers: captions are text-database keys, the screen's source
# holds no caption literal, the land game types stay listed and disabled (docs/ui/menu-screens.md MNU-21, MNU-22).
add_executable(ui_skirmish_setup_tests skirmish_setup_tests.cpp)
target_link_libraries(ui_skirmish_setup_tests PRIVATE eawr::ui_model)
target_compile_features(ui_skirmish_setup_tests PRIVATE cxx_std_20)
target_compile_definitions(ui_skirmish_setup_tests PRIVATE
    EAWR_VIEWER_SOURCE_DIR="${PROJECT_SOURCE_DIR}/apps/viewer/src")
eawr_target_project_warnings(ui_skirmish_setup_tests)
add_test(NAME ui_skirmish_setup_contracts COMMAND ui_skirmish_setup_tests)

# Tier labels (cmake/EawrTestTiers.cmake).
add_executable(ui_team_dock_tests team_dock_tests.cpp)
target_link_libraries(ui_team_dock_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_team_dock_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_team_dock_tests)
add_test(NAME ui_team_dock_contracts COMMAND ui_team_dock_tests)

add_executable(ui_mp_roster_tests mp_roster_tests.cpp)
target_link_libraries(ui_mp_roster_tests PRIVATE eawr::ui_model eawr::sim)
target_compile_features(ui_mp_roster_tests PRIVATE cxx_std_20)
target_compile_definitions(ui_mp_roster_tests PRIVATE EAWR_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
eawr_target_project_warnings(ui_mp_roster_tests)
add_test(NAME ui_mp_roster_contracts COMMAND ui_mp_roster_tests)

add_executable(ui_cursor_tests cursor_tests.cpp)
target_link_libraries(ui_cursor_tests PRIVATE eawr::ui_model)
target_compile_features(ui_cursor_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_cursor_tests)
add_test(NAME ui_cursor_contracts COMMAND ui_cursor_tests)

add_executable(ui_placement_verdict_tests placement_verdict_tests.cpp)
target_link_libraries(ui_placement_verdict_tests PRIVATE eawr::ui_model)
target_compile_features(ui_placement_verdict_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_placement_verdict_tests)
add_test(NAME ui_placement_verdict_contracts COMMAND ui_placement_verdict_tests)

# #2927: the player settings record (defaults, text round trip, damaged files, clamping, option table).
add_executable(ui_settings_tests settings_tests.cpp)
target_link_libraries(ui_settings_tests PRIVATE eawr::ui_model)
target_compile_features(ui_settings_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_settings_tests)
add_test(NAME ui_settings_contracts COMMAND ui_settings_tests)

# #3045: GraphicDetails.xml presets (MeshDetail, TextureMipLevel) and the texture floor the settings take from them.
add_executable(ui_graphic_detail_tests graphic_detail_tests.cpp)
target_include_directories(ui_graphic_detail_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_link_libraries(ui_graphic_detail_tests PRIVATE eawr::ui_model eawr::data)
target_compile_features(ui_graphic_detail_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_graphic_detail_tests)
add_test(NAME ui_graphic_detail_contracts COMMAND ui_graphic_detail_tests)

# RevisedFeatures.xml: the loader, mod overrides and what the settings readers take from it.
add_executable(ui_revised_features_tests revised_features_tests.cpp)
target_link_libraries(ui_revised_features_tests PRIVATE eawr::ui_model)
target_compile_features(ui_revised_features_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_revised_features_tests)
add_test(NAME ui_revised_features_contracts
    COMMAND ui_revised_features_tests "${PROJECT_SOURCE_DIR}/tools/revised_features/RevisedFeatures.xml")

# #9031: the key map model (docs/ui/keyboard-map.md): the generated retail command table, the CBA-10 cross-check,
# chords, effective keys, derived reservations and Restore. The table must match docs/ui/keyboard-map-table.json.
add_executable(ui_key_map_tests key_map_tests.cpp)
target_link_libraries(ui_key_map_tests PRIVATE eawr::ui_model)
target_compile_features(ui_key_map_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_key_map_tests)
add_test(NAME ui_key_map_contracts COMMAND ui_key_map_tests)
# #9031: "Import from game" over a text stand-in for the retail settings (the player's own registry is never read).
add_executable(ui_retail_import_tests retail_import_tests.cpp)
target_link_libraries(ui_retail_import_tests PRIVATE eawr::ui_model)
target_compile_features(ui_retail_import_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_retail_import_tests)
add_test(NAME ui_retail_import_contracts COMMAND ui_retail_import_tests)
# The freshness check is mandatory (PR 3): Python is required above (find_package REQUIRED), so the test never goes missing. It
# compares the generated rows AND the doc's index table with the JSON; the second test proves the check fails on a drifted doc.
add_test(NAME ui_key_map_table_fresh
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/src/presentation/ui/generate_key_map_table.py" --check
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
add_test(NAME ui_key_map_table_check_cases
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_key_map_table_check.py"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")

# #2935: the player profile record (defaults, round trip, damaged files, non-ASCII names and paths, write-back).
add_executable(ui_player_profile_tests player_profile_tests.cpp)
target_link_libraries(ui_player_profile_tests PRIVATE eawr::ui_model)
target_compile_features(ui_player_profile_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_player_profile_tests)
add_test(NAME ui_player_profile_contracts COMMAND ui_player_profile_tests)

# #4043: the overlay's network model (stall ledger, verdict, godot.log summary line).
add_executable(ui_net_perf_tests net_perf_tests.cpp)
target_link_libraries(ui_net_perf_tests PRIVATE eawr::ui_model)
target_compile_features(ui_net_perf_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_net_perf_tests)
add_test(NAME ui_net_perf_contracts COMMAND ui_net_perf_tests)

# #5345: the radio and check glyph slot (every state draws on one line).
add_executable(ui_toggle_layout_tests toggle_layout_tests.cpp)
target_link_libraries(ui_toggle_layout_tests PRIVATE eawr::ui_model)
target_compile_features(ui_toggle_layout_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_toggle_layout_tests)
add_test(NAME ui_toggle_layout_contracts COMMAND ui_toggle_layout_tests)

# #9082/#9080: the shared GameConstants Tooltip_Delay reader.
add_executable(ui_tooltip_delay_tests tooltip_delay_tests.cpp)
target_link_libraries(ui_tooltip_delay_tests PRIVATE eawr::ui_model)
target_compile_features(ui_tooltip_delay_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_tooltip_delay_tests)
add_test(NAME ui_tooltip_delay_contracts COMMAND ui_tooltip_delay_tests)

eawr_label_tests()

# PF cut #3: instanced hull batching, membership and hysteresis (engine-free).
add_executable(ui_hull_batching_tests hull_batching_tests.cpp)
target_link_libraries(ui_hull_batching_tests PRIVATE eawr::ui_model)
target_compile_features(ui_hull_batching_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_hull_batching_tests)
add_test(NAME ui_hull_batching_contracts COMMAND ui_hull_batching_tests)
add_executable(ui_build_label_tests build_label_tests.cpp)
target_link_libraries(ui_build_label_tests PRIVATE eawr::ui_model)
target_compile_features(ui_build_label_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_build_label_tests)
add_test(NAME ui_build_label_contracts COMMAND ui_build_label_tests)

add_executable(ui_planet_search_tests planet_search_tests.cpp)
target_link_libraries(ui_planet_search_tests PRIVATE eawr::ui_data eawr::ui_model)
target_compile_features(ui_planet_search_tests PRIVATE cxx_std_20)
target_compile_definitions(ui_planet_search_tests PRIVATE EAWR_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
eawr_target_project_warnings(ui_planet_search_tests)
add_test(NAME ui_planet_search_contracts COMMAND ui_planet_search_tests)

add_executable(ui_planet_thumbnail_tests planet_thumbnail_tests.cpp)
target_link_libraries(ui_planet_thumbnail_tests PRIVATE eawr::ui_data)
target_compile_features(ui_planet_thumbnail_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_planet_thumbnail_tests)
add_test(NAME ui_planet_thumbnail_contracts COMMAND ui_planet_thumbnail_tests)

add_executable(ui_caption_fit_tests caption_fit_tests.cpp)
target_link_libraries(ui_caption_fit_tests PRIVATE eawr::ui_data)
target_compile_features(ui_caption_fit_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_caption_fit_tests)
add_test(NAME ui_caption_fit_contracts COMMAND ui_caption_fit_tests)

# GC cosmetic shell references are checked without a renderer for every campaign.
add_executable(ui_gc_shell_texture_tests gc_shell_texture_tests.cpp)
target_link_libraries(ui_gc_shell_texture_tests PRIVATE eawr::ui_model)
target_compile_features(ui_gc_shell_texture_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_gc_shell_texture_tests)
add_test(NAME ui_gc_shell_textures COMMAND ui_gc_shell_texture_tests)
foreach(mod IN ITEMS 1145741406 1770851727 1129810972 2712013423)
    add_test(NAME ui_gc_shell_textures_mod_${mod} COMMAND ui_gc_shell_texture_tests --mod-id ${mod})
    set_tests_properties(ui_gc_shell_textures_mod_${mod} PROPERTIES LABELS "mod-data" SKIP_RETURN_CODE 77)
endforeach()

add_executable(ui_height_stalks_tests height_stalks_tests.cpp)
target_link_libraries(ui_height_stalks_tests PRIVATE eawr::ui_model)
target_compile_features(ui_height_stalks_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_height_stalks_tests)
add_test(NAME ui_height_stalks_contracts COMMAND ui_height_stalks_tests)

# The attached-sound silence of a battle script's Hide calls (TL-14, TL-17, WR-37), a viewer header without engine types.
add_executable(ui_script_sound_silence_tests script_sound_silence_tests.cpp)
target_link_libraries(ui_script_sound_silence_tests PRIVATE eawr::sim)
target_compile_features(ui_script_sound_silence_tests PRIVATE cxx_std_20)
eawr_target_project_warnings(ui_script_sound_silence_tests)
add_test(NAME ui_script_sound_silence_contracts COMMAND ui_script_sound_silence_tests)

# Left out of the hosted macOS job (docs/macos-testing.md): these skip with exit code 77 where the host has no GameNetworkingSockets,
# installed mod or game data, and the job requires every skip to print its reason in the form "skipped: <reason>".
foreach(eawr_hosted_unavailable_test
    ui_gc_shell_textures_mod_1129810972
    ui_gc_shell_textures_mod_1145741406
    ui_gc_shell_textures_mod_1770851727
    ui_gc_shell_textures_mod_2712013423
    )
    if(TEST ${eawr_hosted_unavailable_test})
        set_property(TEST ${eawr_hosted_unavailable_test} APPEND PROPERTY LABELS hosted-unavailable)
    endif()
endforeach()
