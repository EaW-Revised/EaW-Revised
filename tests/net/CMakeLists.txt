add_executable(net_transport_tests transport_tests.cpp)
target_link_libraries(net_transport_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_transport_tests)
add_test(NAME net_transport_contracts COMMAND net_transport_tests)
add_executable(net_lockstep_tests
    lockstep_session_tests.cpp
    lockstep_session_agreement_tests.cpp
    lockstep_session_departure_tests.cpp)
target_link_libraries(net_lockstep_tests PRIVATE eawr::net eawr::platform eawr::ui_model)
eawr_target_project_warnings(net_lockstep_tests)
add_test(NAME net_lockstep_contracts COMMAND net_lockstep_tests)
add_executable(net_tcp_transport_tests tcp_transport_tests.cpp)
target_link_libraries(net_tcp_transport_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_tcp_transport_tests)
add_test(NAME net_tcp_transport_contracts COMMAND net_tcp_transport_tests)
# LAN lobby presence and chat: the codec, the directory with a fake clock and two broadcasters over loopback UDP.
add_executable(net_lan_directory_tests lan_directory_tests.cpp)
target_link_libraries(net_lan_directory_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_lan_directory_tests)
add_test(NAME net_lan_directory_contracts COMMAND net_lan_directory_tests)
add_executable(net_desync_monitor_tests desync_monitor_tests.cpp ../../src/platform/net/desync_bundle_sink.cpp)
target_link_libraries(net_desync_monitor_tests PRIVATE eawr::net eawr::platform eawr::script_authoritative)
eawr_target_project_warnings(net_desync_monitor_tests)
add_test(NAME net_desync_monitor_contracts COMMAND net_desync_monitor_tests
    "${PROJECT_SOURCE_DIR}/tests/replay/fixtures/tactical-v2.eawr-replay"
    "${PROJECT_BINARY_DIR}/desync-artifacts")
add_executable(net_desync_session_tests desync_session_tests.cpp ../../src/platform/net/desync_bundle_sink.cpp)
target_link_libraries(net_desync_session_tests PRIVATE eawr::net eawr::platform)
eawr_target_project_warnings(net_desync_session_tests)
add_test(NAME net_desync_session_contracts COMMAND net_desync_session_tests
    "${PROJECT_BINARY_DIR}/desync-session-artifacts")
# Offload-only measurement: a throwaway marker enables this outside normal and nightly runs.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/monitor_bench.enabled")
    add_test(NAME net_desync_monitor_benchmark COMMAND net_desync_session_tests --monitor-benchmark)
    set_tests_properties(net_desync_monitor_benchmark PROPERTIES LABELS "benchmark;batch-only" RUN_SERIAL TRUE TIMEOUT 28800)
endif()
add_executable(net_tactical_debug_tests tactical_debug_tests.cpp)
target_link_libraries(net_tactical_debug_tests PRIVATE eawr::net eawr::platform)
eawr_target_project_warnings(net_tactical_debug_tests)
add_test(NAME net_tactical_debug_contracts COMMAND net_tactical_debug_tests)
add_executable(net_setup_tests setup_tests.cpp)
target_link_libraries(net_setup_tests PRIVATE eawr::net eawr::platform eawr::skirmish)
eawr_target_project_warnings(net_setup_tests)
add_test(NAME net_setup_contracts COMMAND net_setup_tests "${PROJECT_BINARY_DIR}/setup-artifacts")
add_executable(net_setup_tcp_tests setup_tcp_tests.cpp)
target_link_libraries(net_setup_tcp_tests PRIVATE eawr::net eawr::platform)
eawr_target_project_warnings(net_setup_tcp_tests)
add_test(NAME net_setup_tcp_contracts COMMAND net_setup_tcp_tests "${PROJECT_BINARY_DIR}/setup-tcp-artifacts")
# #3768: the galactic-campaign-v1 setup offer (roster codec, two-peer and eight-seat agreement, every refusal before a shared step).
# Stage 2: the adaptive save-transfer pacer against a deterministic fluid bottleneck (single links, a capacity drop, shared uplinks).
add_executable(net_transfer_pacer_tests transfer_pacer_tests.cpp)
target_link_libraries(net_transfer_pacer_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_transfer_pacer_tests)
add_test(NAME net_transfer_pacer_contracts COMMAND net_transfer_pacer_tests)
add_executable(net_galactic_setup_tests galactic_setup_tests.cpp)
target_link_libraries(net_galactic_setup_tests PRIVATE eawr::net eawr::platform eawr::campaign)
eawr_target_project_warnings(net_galactic_setup_tests)
add_test(NAME net_galactic_setup_contracts COMMAND net_galactic_setup_tests)
add_test(NAME net_galactic_large_checkpoint COMMAND net_galactic_setup_tests --large-checkpoint)
add_test(NAME net_gns_checkpoint_timing COMMAND net_galactic_setup_tests --gns-checkpoint)
add_test(NAME net_gns_checkpoint_slow_frame COMMAND net_galactic_setup_tests --gns-checkpoint-slow)
set_tests_properties(net_gns_checkpoint_timing net_gns_checkpoint_slow_frame PROPERTIES
    SKIP_RETURN_CODE 77 TIMEOUT 90 LABELS optional-gns)
add_test(NAME net_checkpoint_worker_contracts COMMAND net_galactic_setup_tests --checkpoint-worker)
set_tests_properties(net_checkpoint_worker_contracts PROPERTIES TIMEOUT 180)
# #11982: a checkpoint into a running match: a free link is used although both games are busy, and game packets on the same uplink wait
# at most 40 ms.
add_test(NAME net_galactic_match_transfer_contracts COMMAND net_galactic_setup_tests --match-transfer)
set_tests_properties(net_galactic_match_transfer_contracts PROPERTIES TIMEOUT 180)
add_test(NAME net_gns_checkpoint_threaded COMMAND net_galactic_setup_tests --gns-checkpoint-threaded)
set_tests_properties(net_gns_checkpoint_threaded PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS optional-gns)
# GCMP-07 (#4363): the lobby GC mode (gc2 options codec and versioning, campaign list, staging refusals, two-peer and nine-seat
# rooms through the real lobby core and the galactic offer; the skirmish options bytes pinned).
add_executable(net_galactic_lobby_tests galactic_lobby_tests.cpp galactic_launch_options_header.cpp)
target_include_directories(net_galactic_lobby_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src/galactic")
target_link_libraries(net_galactic_lobby_tests PRIVATE eawr::net eawr::platform eawr::campaign eawr::platform_net eawr::skirmish eawr::mods)
eawr_target_project_warnings(net_galactic_lobby_tests)
add_test(NAME net_galactic_lobby_contracts COMMAND net_galactic_lobby_tests)
add_test(NAME net_galactic_lobby_save_matrix COMMAND net_galactic_lobby_tests --save-matrix) # #8913
set_tests_properties(net_galactic_lobby_save_matrix PROPERTIES TIMEOUT 900)
# #6503: the nine-seat launch waits on events, not a wall-clock budget; a real hang ends here.
set_tests_properties(net_galactic_lobby_contracts PROPERTIES TIMEOUT 900)
# Hot join C4: a new person's own client, from the entry to its launch.
add_test(NAME net_galactic_newcomer_contracts COMMAND net_galactic_lobby_tests --new-person)
set_tests_properties(net_galactic_newcomer_contracts PROPERTIES TIMEOUT 300)
# legacy #7472: an online lobby's session, handed to the live match, stays adaptive and applies an agreed delay change.
add_test(NAME net_galactic_lobby_online_handover COMMAND net_galactic_lobby_tests --online-handover)
add_test(NAME net_galactic_lobby_stock_ai COMMAND net_galactic_lobby_tests --stock-ai)
# The combined contract measured 776 s on the MSVC pool; allow twice that upper bound.
set_tests_properties(net_galactic_lobby_stock_ai PROPERTIES
    LABELS "long;batch-only" TIMEOUT 1560 SKIP_REGULAR_EXPRESSION "SKIPPED:")
# WGS-P10: a player joins a loaded stock campaign on a faction the AI played, through the real lobby backend.
eawr_add_game_data_test(NAME net_galactic_lobby_stock_loaded_join COMMAND net_galactic_lobby_tests --stock-loaded-join)
set_tests_properties(net_galactic_lobby_stock_loaded_join PROPERTIES LABELS "game-data" TIMEOUT 900 SKIP_RETURN_CODE 77)
# WGS-P04, WGS-P10: the stock galactic AI gives no order for a faction a human took over in a loaded save.
eawr_add_game_data_test(NAME net_galactic_lobby_stock_ai_takeover COMMAND net_galactic_lobby_tests --stock-ai-takeover)
set_tests_properties(net_galactic_lobby_stock_ai_takeover PROPERTIES LABELS "game-data" TIMEOUT 1800 SKIP_RETURN_CODE 77)
# An online versus room whose AI seats are all ambient factions (no authored AI_Player_Control pair) starts without a
# native AI instead of refusing; co-op keeps its AI (GCMP-AI-03). Real lobby, RaW and BFC; skips (77) without the mod.
foreach(mod raw:1129810972 bfc:2712013423)
    string(REPLACE ":" ";" parts "${mod}")
    list(GET parts 0 name)
    list(GET parts 1 id)
    eawr_add_game_data_test(NAME net_galactic_lobby_mod_versus_${name} COMMAND net_galactic_lobby_tests --mod-versus ${id})
    set_tests_properties(net_galactic_lobby_mod_versus_${name} PROPERTIES
        LABELS "game-data;mod-data" TIMEOUT 1800 SKIP_RETURN_CODE 77)
endforeach()
# #8391 (owner 2026-12-11, untagged story events default on in the Revised layer): two peers of one online game on a real stack
# prepare the host's offer and step their own sessions with the rule off and on; both match on every tick, and a stack that ships a
# Multiplayer-flagged event keeps the original rule (RaW). The Remake chain lists no multiplayer campaign: reported, not failed. Skips (77) without the mod.
foreach(mod remake:remake raw:1129810972)
    string(REPLACE ":" ";" parts "${mod}")
    list(GET parts 0 name)
    list(GET parts 1 id)
    eawr_add_game_data_test(NAME net_galactic_lobby_untagged_story_${name} COMMAND net_galactic_lobby_tests --mod-untagged-story ${id} 1500)
    set_tests_properties(net_galactic_lobby_untagged_story_${name} PROPERTIES LABELS "game-data;mod-data" TIMEOUT 3600 SKIP_RETURN_CODE 77)
endforeach()
# Timing probe (not a contract): restores a real saved campaign like the host's Apply and prints the time per phase.
# Each game has its own save variable (#9886): EAWR_RESTORE_SAVE_<workshop id> or EAWR_RESTORE_SAVE_VANILLA; unset, the test skips (77).
eawr_add_game_data_test(NAME net_galactic_lobby_restore_timing COMMAND net_galactic_lobby_tests --restore-timing 3229239424 2)
set_tests_properties(net_galactic_lobby_restore_timing PROPERTIES LABELS "game-data;mod-data;batch-only" TIMEOUT 7200 SKIP_RETURN_CODE 77)
eawr_add_game_data_test(NAME net_galactic_lobby_restore_timing_4 COMMAND net_galactic_lobby_tests --restore-timing 3229239424 4)
set_tests_properties(net_galactic_lobby_restore_timing_4 PROPERTIES LABELS "game-data;mod-data;batch-only" TIMEOUT 7200 SKIP_RETURN_CODE 77)
# #9637: a saved online campaign in which a player left during play, resumed with that player back and others absent: every peer restores,
# the lobby refuses what the scene would refuse, and peers at 1/2/4/8 workers agree. Skips (77) without EAWR_RESTORE_SAVE_3848022526.
eawr_add_game_data_test(NAME net_galactic_lobby_resume_left_player COMMAND net_galactic_lobby_tests --resume-left-player 3848022526 1,2,4,8)
set_tests_properties(net_galactic_lobby_resume_left_player PROPERTIES LABELS "game-data;mod-data;batch-only" TIMEOUT 7200 SKIP_RETURN_CODE 77)
# #8912: the v0.3.9-built 3-human vanilla fixture restores on this build, host first and by the early offer; skips when the file is not on the host.
eawr_add_game_data_test(NAME net_galactic_lobby_restore_fixture_v039 COMMAND net_galactic_lobby_tests --restore-timing - 3)
set_tests_properties(net_galactic_lobby_restore_fixture_v039 PROPERTIES LABELS "game-data;batch-only" TIMEOUT 1200 SKIP_RETURN_CODE 77)
add_executable(net_viewer_lan_tests
    viewer_lan_tests.cpp
    viewer_lan_mesh_tests.cpp
    viewer_lan_staging_tests.cpp
    viewer_lan_recovery_tests.cpp)
target_include_directories(net_viewer_lan_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_link_libraries(net_viewer_lan_tests PRIVATE eawr::platform_net eawr::net eawr::platform eawr::skirmish eawr::ui_model eawr::scene)
eawr_target_project_warnings(net_viewer_lan_tests)
add_test(NAME net_viewer_lan_contracts COMMAND net_viewer_lan_tests)
# Wall-clock budgets (a three-peer deadline step) the hosted Apple runner misses: out of the hosted macOS job, see docs/macos-testing.md.
set_property(TEST net_viewer_lan_contracts APPEND PROPERTY LABELS hosted-wall-clock)
add_test(NAME net_pending_input_contracts COMMAND net_viewer_lan_tests --pending-inputs)
add_test(NAME net_gns_send_rate_forwarding COMMAND net_viewer_lan_tests --send-rate-forwarding)
set_tests_properties(net_gns_send_rate_forwarding PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60 LABELS optional-gns)
# The saved-battle load path builds the unit tables and the data identity once (installed data).
add_executable(net_saved_battle_prepare_tests saved_battle_prepare_tests.cpp)
target_include_directories(net_saved_battle_prepare_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_link_libraries(net_saved_battle_prepare_tests PRIVATE eawr::platform_net eawr::platform eawr::skirmish eawr::scene)
eawr_target_project_warnings(net_saved_battle_prepare_tests)
eawr_add_game_data_test(NAME net_saved_battle_prepare_installed_contracts COMMAND net_saved_battle_prepare_tests)
# A single-player skirmish prepared ahead of Start (own model store, read-ahead) equals the Start path (installed data).
add_executable(net_skirmish_prepared_ahead_tests skirmish_prepared_ahead_tests.cpp)
target_include_directories(net_skirmish_prepared_ahead_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_link_libraries(net_skirmish_prepared_ahead_tests PRIVATE eawr::platform_net eawr::platform eawr::skirmish eawr::scene)
eawr_target_project_warnings(net_skirmish_prepared_ahead_tests)
eawr_add_game_data_test(NAME net_skirmish_prepared_ahead_installed_contracts COMMAND net_skirmish_prepared_ahead_tests)
# A LAN/online start hands the room's kept preparation to the live battle's options.
add_executable(net_lan_start_inputs_tests lan_start_inputs_tests.cpp)
target_include_directories(net_lan_start_inputs_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_link_libraries(net_lan_start_inputs_tests PRIVATE eawr::platform_net eawr::platform eawr::skirmish eawr::ui_model eawr::scene eawr::presentation)
eawr_target_project_warnings(net_lan_start_inputs_tests)
add_test(NAME net_lan_start_inputs_contracts COMMAND net_lan_start_inputs_tests)
add_executable(net_tcp_lockstep_tests tcp_lockstep_tests.cpp)
target_link_libraries(net_tcp_lockstep_tests PRIVATE eawr::net eawr::platform)
eawr_target_project_warnings(net_tcp_lockstep_tests)
add_test(NAME net_tcp_lockstep_battle COMMAND net_tcp_lockstep_tests)
add_executable(net_gns_dependency_smoke gns_dependency/smoke.cpp)
target_link_libraries(net_gns_dependency_smoke PRIVATE eawr::net)
target_compile_features(net_gns_dependency_smoke PRIVATE cxx_std_20)
eawr_target_project_warnings(net_gns_dependency_smoke)
add_test(NAME net_gns_dependency_smoke COMMAND net_gns_dependency_smoke)
set_tests_properties(net_gns_dependency_smoke PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)

find_package(Threads REQUIRED)
add_executable(net_gns_link_stats_tests gns_link_stats_tests.cpp)
target_link_libraries(net_gns_link_stats_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_gns_link_stats_tests)
add_test(NAME net_gns_link_stats_contracts COMMAND net_gns_link_stats_tests)

add_executable(net_gns_route_health_tests gns_route_health_tests.cpp)
target_link_libraries(net_gns_route_health_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_gns_route_health_tests)
add_test(NAME net_gns_route_health_contracts COMMAND net_gns_route_health_tests)

add_executable(net_gns_frame_codec_tests gns_frame_codec_tests.cpp)
target_link_libraries(net_gns_frame_codec_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_gns_frame_codec_tests)
add_test(NAME net_gns_frame_codec_contracts COMMAND net_gns_frame_codec_tests)

add_executable(net_gns_introduced_tests gns_introduced_tests.cpp)
target_link_libraries(net_gns_introduced_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_gns_introduced_tests)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME net_gns_introduced_paths COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_introduced_processes.py" "$<TARGET_FILE:net_gns_introduced_tests>")
set_tests_properties(net_gns_introduced_paths PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
# #14094: a lab run's online pair meets over 127.0.0.1 alone (cmake/EawrGnsLoopback.cmake).
add_test(NAME net_gns_introduced_loopback COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_introduced_processes.py" "$<TARGET_FILE:net_gns_introduced_tests>" loopback)
set_tests_properties(net_gns_introduced_loopback PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120
    ENVIRONMENT "EAWR_NET_LOOPBACK=1")

# #3912: a relayed pair through a TURN server whose permissions and allocations expire after a few seconds. GNS must
# keep refreshing its permission; before the carried patch (cmake/EawrGnsTurnPermissionRefresh.cmake) the relay went
# silent after one permission lifetime while the connection still reported Connected.
add_test(NAME net_gns_turn_permission COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_turn_processes.py" "$<TARGET_FILE:net_gns_introduced_tests>" permission)
set_tests_properties(net_gns_turn_permission PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 150)
# The same server turns into a dead path: the link must name it (EAWR-NET-1507) long before GNS's own timeout.
add_test(NAME net_gns_turn_silent COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_turn_processes.py" "$<TARGET_FILE:net_gns_introduced_tests>" silent)
set_tests_properties(net_gns_turn_silent PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 150)
# The server rotates its nonce: every Refresh and CreatePermission is answered with 438 Stale Nonce first and must be
# repeated with the new one (the pinned client treated that reply as success and never refreshed again).
add_test(NAME net_gns_turn_nonce COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_turn_processes.py" "$<TARGET_FILE:net_gns_introduced_tests>" nonce)
set_tests_properties(net_gns_turn_nonce PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 150)

# A denied CGNAT candidate must not poison the real relay IP's permission or its refreshes.
add_test(NAME net_gns_turn_denied COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_turn_processes.py" "$<TARGET_FILE:net_gns_introduced_tests>" denied)
set_tests_properties(net_gns_turn_denied PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 150)
# No CreatePermission is answered for longer than one STUN retransmit chain, then the server recovers: the pair must open.
add_test(NAME net_gns_turn_timeout COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_turn_processes.py" "$<TARGET_FILE:net_gns_introduced_tests>" timeout)
set_tests_properties(net_gns_turn_timeout PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 150)
# Relay-only on one side only: the pair is relayed and the relay-only peer never shows its own address (#7532).
foreach(side host guest)
    add_test(NAME net_gns_turn_relay_only_${side} COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/gns_turn_processes.py" "$<TARGET_FILE:net_gns_introduced_tests>" relay-only-${side})
    set_tests_properties(net_gns_turn_relay_only_${side} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 150)
endforeach()

# The fake TURN server's loss knob (relay-switch tests): pure Python, no GNS.
add_test(NAME net_gns_turn_loss_rig COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/gns_turn_loss_check.py")
set_tests_properties(net_gns_turn_loss_rig PROPERTIES TIMEOUT 60)

# N-peer room mesh (N2): member processes meshed through a loopback room broker. The nine-member case skips (77)
# unless EAWR_GNS_MESH_NINE=1; it runs once per slice at its final head, not per PR.
add_executable(net_gns_mesh_tests gns_mesh_tests.cpp)
target_link_libraries(net_gns_mesh_tests PRIVATE eawr::net eawr::platform Threads::Threads)
eawr_target_project_warnings(net_gns_mesh_tests)
add_test(NAME net_gns_mesh_paths COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_mesh_processes.py" "$<TARGET_FILE:net_gns_mesh_tests>")
set_tests_properties(net_gns_mesh_paths PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
add_test(NAME net_gns_lobby_retry COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_mesh_processes.py" "$<TARGET_FILE:net_gns_mesh_tests>" lobby_retry)
set_tests_properties(net_gns_lobby_retry PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
add_test(NAME net_gns_mesh_nine COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_mesh_processes.py" "$<TARGET_FILE:net_gns_mesh_tests>" nine)
set_tests_properties(net_gns_mesh_nine PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
# #4021: six members, a pair silent twice 36 s apart (repaired both times), and the same with seat 5 unable to re-attach.
add_test(NAME net_gns_mesh_twice COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_mesh_processes.py" "$<TARGET_FILE:net_gns_mesh_tests>" twice)
set_tests_properties(net_gns_mesh_twice PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
# Hot join PR E: the same two drops under ONE epoch, a new repair attempt (fresh room attachment) per drop.
add_test(NAME net_gns_mesh_attempt_twice COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_mesh_processes.py" "$<TARGET_FILE:net_gns_mesh_tests>" attempt_twice)
set_tests_properties(net_gns_mesh_attempt_twice PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
add_test(NAME net_gns_mesh_hold_expired COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_mesh_processes.py" "$<TARGET_FILE:net_gns_mesh_tests>" hold_expired)
set_tests_properties(net_gns_mesh_hold_expired PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
# The second acceptor arms its repair 3 s after the dialer has dialled with the new epoch's material.
add_test(NAME net_gns_mesh_twice_late COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_mesh_processes.py" "$<TARGET_FILE:net_gns_mesh_tests>" twice_late)
set_tests_properties(net_gns_mesh_twice_late PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
# A pair the acceptor gave up on is not revived by the dialer's late request; only one of its two seats leaves.
add_test(NAME net_gns_mesh_gave_up COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_mesh_processes.py" "$<TARGET_FILE:net_gns_mesh_tests>" gave_up)
set_tests_properties(net_gns_mesh_gave_up PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
# #10108: more than a pair's 2 MB native send buffer in one burst arrives whole and in order.
add_test(NAME net_gns_mesh_bulk COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_mesh_processes.py" "$<TARGET_FILE:net_gns_mesh_tests>" bulk)
set_tests_properties(net_gns_mesh_bulk PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
# Hot join C1: a new person takes a seat of a locked room. The transport's part only; the match does not call it yet.
foreach(eawr_handover_set handover handover_faults handover_refused handover_empty handover_early handover_host_gone)
    add_test(NAME net_gns_mesh_${eawr_handover_set} COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/gns_mesh_processes.py" "$<TARGET_FILE:net_gns_mesh_tests>" ${eawr_handover_set})
    set_tests_properties(net_gns_mesh_${eawr_handover_set} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
endforeach()
# Explicit final-head qualification; ordinary ^net_ selections keep the env-gated test above.
add_test(NAME gns_mesh_nine_process COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_mesh_processes.py" "$<TARGET_FILE:net_gns_mesh_tests>" nine)
set_tests_properties(gns_mesh_nine_process PROPERTIES ENVIRONMENT "EAWR_GNS_MESH_NINE=1" SKIP_RETURN_CODE 77 TIMEOUT 600)

add_executable(net_gns_signalling_tests gns_signalling_tests.cpp)
target_link_libraries(net_gns_signalling_tests PRIVATE eawr::net Threads::Threads)
eawr_target_project_warnings(net_gns_signalling_tests)
add_test(NAME net_gns_signalling_contracts COMMAND net_gns_signalling_tests)

# The TURN server lists GNS gets from the issued credentials (provider fallback): no GNS, no service.
add_executable(net_gns_turn_lists_tests gns_turn_lists_tests.cpp)
target_include_directories(net_gns_turn_lists_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/net")
target_link_libraries(net_gns_turn_lists_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_gns_turn_lists_tests)
add_test(NAME net_gns_turn_lists_contracts COMMAND net_gns_turn_lists_tests)

add_executable(net_gns_transport_tests gns_transport_tests.cpp)
target_link_libraries(net_gns_transport_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_gns_transport_tests)
add_test(NAME net_gns_transport_contracts COMMAND net_gns_transport_tests)
add_test(NAME net_gns_wan_zero_loss COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_wan_processes.py" "$<TARGET_FILE:net_gns_transport_tests>"
    --loss 0 --out "${PROJECT_BINARY_DIR}/gns-wan-zero-artifacts")
add_test(NAME net_gns_wan_lockstep COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_wan_processes.py" "$<TARGET_FILE:net_gns_transport_tests>"
    --out "${PROJECT_BINARY_DIR}/gns-wan-artifacts")
add_test(NAME net_gns_wan_bulk COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_wan_processes.py" "$<TARGET_FILE:net_gns_transport_tests>"
    --loss 0 --ticks 60 --bulk-bytes 65536 --out "${PROJECT_BINARY_DIR}/gns-wan-bulk-artifacts")
# 1 MB (one frame, under the 1 MiB limit) across a 20 Mbit / 80 ms path: at the 64 KiB/s minimum this takes ~16 s, with the 512 KiB/s floor about 2 s.
add_test(NAME net_gns_wan_bulk_20mbit COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_wan_processes.py" "$<TARGET_FILE:net_gns_transport_tests>"
    --loss 0 --ticks 60 --rtt-ms 80 --bytes-per-second 2500000 --queue 64 --bulk-bytes 1000000 --bulk-floor 524288 --max-bulk-ms 8000
    --out "${PROJECT_BINARY_DIR}/gns-wan-bulk-20mbit-artifacts")
# Measurement only (stage 2 design input): does lowering a live link's send-rate bounds take effect? Prints STEP lines.
add_test(NAME net_gns_wan_rate_probe COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_wan_processes.py" "$<TARGET_FILE:net_gns_transport_tests>"
    --loss 0 --ticks 60 --rtt-ms 80 --bytes-per-second 2500000 --queue 64 --rate-probe
    --out "${PROJECT_BINARY_DIR}/gns-wan-rate-probe-artifacts")
# Baseline for the number above: the same path without the floor lift (prints elapsed, asserts only completion).
add_test(NAME net_gns_wan_bulk_20mbit_base COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_wan_processes.py" "$<TARGET_FILE:net_gns_transport_tests>"
    --loss 0 --ticks 60 --rtt-ms 80 --bytes-per-second 2500000 --queue 64 --bulk-bytes 1000000
    --out "${PROJECT_BINARY_DIR}/gns-wan-bulk-20mbit-base-artifacts")
# #11139: a real checkpoint transfer (worker + pacer) over the shaped path. Without link stats / send-rate limits forwarded through the
# worker the pacer never runs (controlled=no) and GNS sends at its default ~125 KB/s: 4 MB then takes ~64 s.
# 13 MB guards the rate increase (#11186): held at its 512 KiB/s start the transfer takes ~26 s.
add_test(NAME net_gns_wan_save_transfer COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_wan_processes.py" "$<TARGET_FILE:net_galactic_setup_tests>"
    --loss 0 --ticks 60 --rtt-ms 80 --bytes-per-second 2500000 --queue 64 --save-bytes 4000000 --max-save-ms 30000
    --out "${PROJECT_BINARY_DIR}/gns-wan-save-artifacts")
add_test(NAME net_gns_wan_save_transfer_13mb COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_wan_processes.py" "$<TARGET_FILE:net_galactic_setup_tests>"
    --loss 0 --ticks 60 --rtt-ms 80 --bytes-per-second 2500000 --queue 64 --save-bytes 13000000 --max-save-ms 20000
    --out "${PROJECT_BINARY_DIR}/gns-wan-save-13mb-artifacts")
set_tests_properties(net_gns_wan_zero_loss net_gns_wan_lockstep net_gns_wan_bulk net_gns_wan_bulk_20mbit net_gns_wan_bulk_20mbit_base net_gns_wan_rate_probe net_gns_wan_save_transfer net_gns_wan_save_transfer_13mb PROPERTIES
    SKIP_RETURN_CODE 77 TIMEOUT 200 RUN_SERIAL TRUE LABELS optional-gns)
# #9004: one save to three guests at once over the host's single 2 Mbit uplink. The payload alone needs 18 s of it, a run takes about 25 s.
add_test(NAME net_gns_wan_save_transfer_three_guests COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_wan_processes.py" "$<TARGET_FILE:net_galactic_setup_tests>"
    --guests 3 --loss 0 --rtt-ms 80 --bytes-per-second 250000 --queue 64 --save-bytes 1500000 --max-save-ms 40000
    --out "${PROJECT_BINARY_DIR}/gns-wan-save-three-guests-artifacts")
set_tests_properties(net_gns_wan_save_transfer_three_guests PROPERTIES
    SKIP_RETURN_CODE 77 TIMEOUT 200 RUN_SERIAL TRUE LABELS optional-gns)
add_executable(net_gns_campaign_wan_tests gns_campaign_wan_tests.cpp)
target_link_libraries(net_gns_campaign_wan_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_gns_campaign_wan_tests)
# The WAN proxies' receive step, without GNS.
add_test(NAME net_gns_wan_proxy_check COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/gns_wan_proxy_check.py")
set_tests_properties(net_gns_wan_proxy_check PROPERTIES TIMEOUT 60)
foreach(rtt 50 100 150 250)
    add_test(NAME net_gc_9640_rtt_${rtt} COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/gns_campaign_wan_processes.py" "$<TARGET_FILE:net_gns_campaign_wan_tests>"
        --ticks 300 --loss 0 --jitter-ms 0 --rtt-ms ${rtt} --polling continuous
        --out "${PROJECT_BINARY_DIR}/gc-9640-rtt-${rtt}")
    set_tests_properties(net_gc_9640_rtt_${rtt} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 280 RUN_SERIAL TRUE LABELS optional-gns)
endforeach()
add_test(NAME net_gns_campaign_wan_timing COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_campaign_wan_processes.py" "$<TARGET_FILE:net_gns_campaign_wan_tests>"
    --polling continuous --out "${PROJECT_BINARY_DIR}/gns-campaign-wan-artifacts")
set_tests_properties(net_gns_campaign_wan_timing PROPERTIES
    SKIP_RETURN_CODE 77 TIMEOUT 280 RUN_SERIAL TRUE LABELS optional-gns)
add_test(NAME net_gns_hash_interval_wan COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_campaign_wan_processes.py" "$<TARGET_FILE:net_gns_campaign_wan_tests>"
    --policies adaptive skirmish --polling continuous --intervals 30 150 --phase-lags 0 100
    --out "${PROJECT_BINARY_DIR}/gns-hash-interval-artifacts")
set_tests_properties(net_gns_hash_interval_wan PROPERTIES
    SKIP_RETURN_CODE 77 TIMEOUT 400 RUN_SERIAL TRUE LABELS optional-gns)
add_test(NAME net_gns_deferred_compare_wan COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/gns_campaign_wan_processes.py" "$<TARGET_FILE:net_gns_campaign_wan_tests>"
    --policies skirmish --polling continuous --intervals 150 --phase-lags 0 --deferred off on
    --out "${PROJECT_BINARY_DIR}/gns-deferred-compare-artifacts")
set_tests_properties(net_gns_deferred_compare_wan PROPERTIES
    SKIP_RETURN_CODE 77 TIMEOUT 280 RUN_SERIAL TRUE LABELS optional-gns)
foreach(polling tick continuous)
    add_test(NAME net_gns_skirmish_service_${polling} COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/gns_campaign_wan_processes.py" "$<TARGET_FILE:net_gns_campaign_wan_tests>"
        --policies skirmish --polling ${polling} --out "${PROJECT_BINARY_DIR}/gns-skirmish-service-${polling}-artifacts")
    set_tests_properties(net_gns_skirmish_service_${polling} PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 150 RUN_SERIAL TRUE LABELS optional-gns)
endforeach()
set_tests_properties(net_gns_transport_contracts PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
add_test(NAME net_gns_turn_refusal_contracts COMMAND net_gns_transport_tests --turn-refusals)
set_tests_properties(net_gns_turn_refusal_contracts PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)

# Reuse the same assertions and fixtures over real GNS loopback UDP.
foreach(case setup lockstep desync)
    if(case STREQUAL "setup")
        set(source setup_tcp_tests.cpp)
        set(argument "${PROJECT_BINARY_DIR}/setup-gns-artifacts")
    elseif(case STREQUAL "lockstep")
        set(source tcp_lockstep_tests.cpp)
        set(argument "")
    else()
        set(source desync_session_tests.cpp ../../src/platform/net/desync_bundle_sink.cpp)
        set(argument "${PROJECT_BINARY_DIR}/desync-gns-artifacts")
    endif()
    add_executable(net_gns_${case}_tests ${source})
    target_compile_definitions(net_gns_${case}_tests PRIVATE EAWR_TEST_GNS=1)
    target_link_libraries(net_gns_${case}_tests PRIVATE eawr::net eawr::platform)
    eawr_target_project_warnings(net_gns_${case}_tests)
    add_test(NAME net_gns_${case}_contracts COMMAND net_gns_${case}_tests ${argument})
    set_tests_properties(net_gns_${case}_contracts PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
endforeach()

add_executable(net_mesh_tests mesh_tests.cpp)
target_link_libraries(net_mesh_tests PRIVATE eawr::net eawr::platform)
eawr_target_project_warnings(net_mesh_tests)
add_test(NAME net_mesh_contracts COMMAND net_mesh_tests)
add_executable(net_mesh_policy_tests mesh_policy_tests.cpp)
target_link_libraries(net_mesh_policy_tests PRIVATE eawr::net Threads::Threads)
eawr_target_project_warnings(net_mesh_policy_tests)
add_test(NAME net_mesh_policy_contracts COMMAND net_mesh_policy_tests)
# N-peer pair-loss agreement (N4): the incident driver, then LockstepSession with cuttable pairs, then the same over the real
# tactical simulation with 1/2/4/8 sim workers. None needs GNS or a service.
add_executable(net_mesh_incident_tests mesh_incident_tests.cpp)
target_link_libraries(net_mesh_incident_tests PRIVATE eawr::net Threads::Threads)
eawr_target_project_warnings(net_mesh_incident_tests)
add_test(NAME net_mesh_incident_contracts COMMAND net_mesh_incident_tests)
set_tests_properties(net_mesh_incident_contracts PROPERTIES TIMEOUT 300)
# Relay churn at six and nine seats (#4021): silent pairs during a pending restoration, churn that outlasts a window, a dead pair
# amid churn, and seeded cascades. In-process, no GNS.
add_executable(net_mesh_cascade_tests mesh_cascade_tests.cpp)
target_link_libraries(net_mesh_cascade_tests PRIVATE eawr::net Threads::Threads)
eawr_target_project_warnings(net_mesh_cascade_tests)
add_test(NAME net_mesh_cascade_contracts COMMAND net_mesh_cascade_tests)
add_test(NAME net_mesh_silent_seat_contracts COMMAND net_mesh_cascade_tests silent-seat)
set_tests_properties(net_mesh_silent_seat_contracts PROPERTIES TIMEOUT 600)
set_tests_properties(net_mesh_cascade_contracts PROPERTIES TIMEOUT 600)
add_executable(net_mesh_session_tests mesh_session_tests.cpp)
target_link_libraries(net_mesh_session_tests PRIVATE eawr::net eawr::platform Threads::Threads)
eawr_target_project_warnings(net_mesh_session_tests)
add_test(NAME net_mesh_session_contracts COMMAND net_mesh_session_tests)
set_tests_properties(net_mesh_session_contracts PROPERTIES TIMEOUT 600)
foreach(attack early_window_12 early_window_20 future_rows uncovered_frontier departed_target shared_budget recovery_vote)
    add_test(NAME net_mesh_attack_${attack} COMMAND net_mesh_session_tests ${attack})
    set_tests_properties(net_mesh_attack_${attack} PROPERTIES TIMEOUT 300)
endforeach()
add_executable(net_mesh_session_workers_tests mesh_session_workers_tests.cpp)
target_link_libraries(net_mesh_session_workers_tests PRIVATE eawr::net eawr::platform Threads::Threads)
eawr_target_project_warnings(net_mesh_session_workers_tests)
add_test(NAME net_mesh_session_worker_contracts COMMAND net_mesh_session_workers_tests)
set_tests_properties(net_mesh_session_worker_contracts PROPERTIES TIMEOUT 300)
add_executable(net_port_mapping_tests port_mapping_tests.cpp)
target_link_libraries(net_port_mapping_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_port_mapping_tests)
add_test(NAME net_port_mapping_contracts COMMAND net_port_mapping_tests)
add_executable(net_reconnect_tests reconnect_tests.cpp)
target_link_libraries(net_reconnect_tests PRIVATE eawr::net eawr::platform)
eawr_target_project_warnings(net_reconnect_tests)
add_test(NAME net_reconnect_contracts COMMAND net_reconnect_tests)
add_executable(net_online_lobby_source_tests online_lobby_source_tests.cpp)
target_include_directories(net_online_lobby_source_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/net")
target_link_libraries(net_online_lobby_source_tests PRIVATE eawr::relay)
eawr_target_project_warnings(net_online_lobby_source_tests)
add_test(NAME net_online_lobby_source_contracts COMMAND net_online_lobby_source_tests)
set_tests_properties(net_online_lobby_source_contracts PROPERTIES TIMEOUT 30)
add_executable(net_relay_disabled_tests relay_disabled_tests.cpp)
target_link_libraries(net_relay_disabled_tests PRIVATE eawr::relay)
eawr_target_project_warnings(net_relay_disabled_tests)
add_test(NAME net_relay_disabled_contracts COMMAND net_relay_disabled_tests)
if(EAWR_ENABLE_RELAY)
    add_executable(net_viewer_online_tests viewer_online_tests.cpp)
    target_include_directories(net_viewer_online_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
    target_link_libraries(net_viewer_online_tests PRIVATE eawr::platform_net eawr::net eawr::platform eawr::skirmish eawr::ui_model)
    eawr_target_project_warnings(net_viewer_online_tests)
    # The process harness must launch the relay built from this same checkout,
    # including when an offload job selects only this test target.
    add_dependencies(net_viewer_online_tests eawr_relay_server)
    add_test(NAME net_viewer_online_contracts COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/viewer_online_processes.py" "$<TARGET_FILE:net_viewer_online_tests>"
        "$<TARGET_FILE:eawr_relay_server>" "${PROJECT_BINARY_DIR}/online-bridge-artifacts")
    set_tests_properties(net_viewer_online_contracts PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 150)
    add_executable(net_relay_server_tests relay_server_tests.cpp)
    target_include_directories(net_relay_server_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/net")
    target_link_libraries(net_relay_server_tests PRIVATE eawr_relay_service Threads::Threads)
    eawr_target_project_warnings(net_relay_server_tests)
    add_test(NAME net_relay_server_contracts COMMAND net_relay_server_tests "${PROJECT_BINARY_DIR}/relay-test-artifacts")
    set_tests_properties(net_relay_server_contracts PROPERTIES TIMEOUT 180)
    add_executable(net_relay_stats_tests relay_stats_tests.cpp)
    target_include_directories(net_relay_stats_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/net")
    target_link_libraries(net_relay_stats_tests PRIVATE eawr_relay_service Threads::Threads)
    eawr_target_project_warnings(net_relay_stats_tests)
    add_test(NAME net_relay_stats_contracts COMMAND net_relay_stats_tests "${PROJECT_BINARY_DIR}/relay-stats-artifacts")
    set_tests_properties(net_relay_stats_contracts PROPERTIES TIMEOUT 60)
    # The real program from several client addresses, stopped and started again: no address in its output, files or reports.
    add_test(NAME net_relay_stats_process COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/relay_stats_processes.py" "$<TARGET_FILE:eawr_relay_server>"
        "${PROJECT_BINARY_DIR}/relay-stats-artifacts")
    set_tests_properties(net_relay_stats_process PROPERTIES TIMEOUT 60)
    add_executable(net_relay_cloudflare_tests relay_cloudflare_tests.cpp)
    target_include_directories(net_relay_cloudflare_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/net")
    target_link_libraries(net_relay_cloudflare_tests PRIVATE eawr_relay_service Threads::Threads)
    eawr_target_project_warnings(net_relay_cloudflare_tests)
    add_test(NAME net_relay_cloudflare_contracts COMMAND net_relay_cloudflare_tests "${PROJECT_BINARY_DIR}/relay-cloudflare-artifacts")
    set_tests_properties(net_relay_cloudflare_contracts PROPERTIES TIMEOUT 90)
    add_executable(net_relay_room_tests relay_room_tests.cpp)
    target_include_directories(net_relay_room_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/net")
    target_link_libraries(net_relay_room_tests PRIVATE eawr_relay_service Threads::Threads)
    eawr_target_project_warnings(net_relay_room_tests)
    add_test(NAME net_relay_room_contracts COMMAND net_relay_room_tests "${PROJECT_BINARY_DIR}/relay-room-artifacts")
    set_tests_properties(net_relay_room_contracts PROPERTIES TIMEOUT 180)
    add_executable(net_relay_claim_tests relay_claim_tests.cpp)
    target_include_directories(net_relay_claim_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/net")
    target_link_libraries(net_relay_claim_tests PRIVATE eawr_relay_service Threads::Threads)
    eawr_target_project_warnings(net_relay_claim_tests)
    add_test(NAME net_relay_claim_contracts COMMAND net_relay_claim_tests "${PROJECT_BINARY_DIR}/relay-claim-artifacts")
    set_tests_properties(net_relay_claim_contracts PROPERTIES TIMEOUT 120)
    # The same against the real program: a stranger in a process of its own takes a seat. Raw wire, so it runs on any relay build.
    add_test(NAME net_relay_claim_process COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/relay_claim_processes.py" "$<TARGET_FILE:eawr_relay_server>"
        "${PROJECT_BINARY_DIR}/relay-claim-artifacts")
    set_tests_properties(net_relay_claim_process PROPERTIES TIMEOUT 90)
    add_test(NAME net_relay_server_process COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/relay_server_processes.py" "$<TARGET_FILE:eawr_relay_server>"
        "${PROJECT_BINARY_DIR}/relay-process-artifacts")
    set_tests_properties(net_relay_server_process PROPERTIES TIMEOUT 90)
    # Small load smoke: 64 browsing players against a relay capped at 128 connections, then a couple of players more.
    # The full-size run (up to the default cap) is tools/net/relay_load_smoke.py <eawr_relay_server> without other arguments.
    # The script bounds its own runtime (--max-seconds, default 100) below the TIMEOUT so CTest never orphans the relay.
    add_test(NAME net_relay_load_smoke COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/tools/net/relay_load_smoke.py" "$<TARGET_FILE:eawr_relay_server>"
        --steps 16,64 --max-connections 128)
    set_tests_properties(net_relay_load_smoke PROPERTIES TIMEOUT 120)
    # Stages only the relay Dockerfile's build-stage COPY inputs and runs its cmake steps there (Linux; skips elsewhere).
    add_test(NAME net_relay_dockerfile_stage COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/relay_dockerfile_stage.py" "${PROJECT_SOURCE_DIR}")
    set_tests_properties(net_relay_dockerfile_stage PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
endif()
add_executable(net_lan_credentials_tests lan_credentials_tests.cpp)
target_link_libraries(net_lan_credentials_tests PRIVATE eawr::net eawr::platform)
eawr_target_project_warnings(net_lan_credentials_tests)
add_test(NAME net_lan_credentials_contracts COMMAND net_lan_credentials_tests)
add_executable(net_galactic_join_tests galactic_join_tests.cpp)
target_link_libraries(net_galactic_join_tests PRIVATE eawr::net eawr::platform)
eawr_target_project_warnings(net_galactic_join_tests)
add_test(NAME net_galactic_join_contracts COMMAND net_galactic_join_tests)
add_executable(net_lobby_session_tests lobby_session_tests.cpp)
target_link_libraries(net_lobby_session_tests PRIVATE eawr::net eawr::platform eawr::skirmish eawr::mods)
eawr_target_project_warnings(net_lobby_session_tests)
add_test(NAME net_lobby_session_contracts COMMAND net_lobby_session_tests)

add_executable(net_galactic_adapter_tests galactic_adapter_tests.cpp)
target_link_libraries(net_galactic_adapter_tests PRIVATE eawr::net_galactic eawr::platform)
eawr_target_project_warnings(net_galactic_adapter_tests)
add_test(NAME net_galactic_adapter_contracts COMMAND net_galactic_adapter_tests)
set_tests_properties(net_galactic_adapter_contracts PROPERTIES TIMEOUT 600)

add_executable(net_galactic_live_driver_tests galactic_live_driver_tests.cpp)
target_link_libraries(net_galactic_live_driver_tests PRIVATE eawr::platform_net_galactic eawr::net_galactic eawr::platform eawr::ui_model)
eawr_target_project_warnings(net_galactic_live_driver_tests)
add_test(NAME net_galactic_live_driver_contracts COMMAND net_galactic_live_driver_tests)
add_test(NAME net_galactic_hot_join_contracts COMMAND net_galactic_live_driver_tests --hot-join)
set_tests_properties(net_galactic_hot_join_contracts PROPERTIES TIMEOUT 600)
add_test(NAME net_galactic_save_barrier_contracts COMMAND net_galactic_live_driver_tests --save-barrier)
set_tests_properties(net_galactic_save_barrier_contracts PROPERTIES TIMEOUT 300)
add_test(NAME net_galactic_deferred_contracts COMMAND net_galactic_live_driver_tests --deferred)
set_tests_properties(net_galactic_deferred_contracts PROPERTIES TIMEOUT 180)
add_test(NAME net_galactic_slow_restore_contracts COMMAND net_galactic_live_driver_tests --slow-restore)
set_tests_properties(net_galactic_slow_restore_contracts PROPERTIES TIMEOUT 180)
add_test(NAME net_galactic_two_recoveries_contracts COMMAND net_galactic_live_driver_tests --two-recoveries)
set_tests_properties(net_galactic_two_recoveries_contracts PROPERTIES TIMEOUT 300)
add_test(NAME net_galactic_new_person_seats_contracts COMMAND net_galactic_live_driver_tests --new-person seats)
add_test(NAME net_galactic_new_person_added_row_contracts COMMAND net_galactic_live_driver_tests --new-person added-row)
add_test(NAME net_galactic_new_person_failures_contracts COMMAND net_galactic_live_driver_tests --new-person failures)
add_test(NAME net_galactic_new_person_drops_contracts COMMAND net_galactic_live_driver_tests --new-person drops)
add_test(NAME net_galactic_new_person_holds_contracts COMMAND net_galactic_live_driver_tests --new-person holds)
add_test(NAME net_galactic_new_person_mixed_contracts COMMAND net_galactic_live_driver_tests --new-person mixed)
add_test(NAME net_galactic_new_person_together_contracts COMMAND net_galactic_live_driver_tests --new-person together)
set_tests_properties(net_galactic_new_person_added_row_contracts net_galactic_new_person_drops_contracts
    net_galactic_new_person_together_contracts PROPERTIES TIMEOUT 900)
set_tests_properties(net_galactic_new_person_seats_contracts net_galactic_new_person_failures_contracts
    net_galactic_new_person_mixed_contracts net_galactic_new_person_holds_contracts PROPERTIES TIMEOUT 600)
add_test(NAME net_galactic_removed_player_lan_contracts COMMAND net_galactic_live_driver_tests --removed-player lan)
add_test(NAME net_galactic_removed_player_online_contracts COMMAND net_galactic_live_driver_tests --removed-player online)
set_tests_properties(net_galactic_removed_player_lan_contracts net_galactic_removed_player_online_contracts PROPERTIES TIMEOUT 300)
add_test(NAME net_galactic_save_during_return_contracts COMMAND net_galactic_live_driver_tests --save-during-return)
set_tests_properties(net_galactic_save_during_return_contracts PROPERTIES TIMEOUT 300)
# #4371: seven seeds, one per player count from 2 to 8. Longer runs by hand: docs/nightly-soak.md.
add_test(NAME net_galactic_campaign_soak COMMAND net_galactic_live_driver_tests --soak)
set_tests_properties(net_galactic_campaign_soak PROPERTIES TIMEOUT 600)
add_test(NAME net_galactic_live_raid_contracts COMMAND net_galactic_live_driver_tests --raid)
add_test(NAME net_galactic_live_corruption_contracts COMMAND net_galactic_live_driver_tests --corruption)
set_tests_properties(net_galactic_live_corruption_contracts PROPERTIES TIMEOUT 120)
add_test(NAME net_galactic_netdiag_contracts COMMAND net_galactic_live_driver_tests --netdiag)
add_test(NAME net_galactic_adaptive_contracts COMMAND net_galactic_live_driver_tests --adaptive)
set_tests_properties(net_galactic_adaptive_contracts PROPERTIES TIMEOUT 300)
set_tests_properties(net_galactic_netdiag_contracts PROPERTIES TIMEOUT 120)
add_test(NAME net_galactic_mp_arbitration_contracts COMMAND net_galactic_live_driver_tests --arbitration)
add_test(NAME net_galactic_mp_forfeit_retreat COMMAND net_galactic_live_driver_tests --forfeit)
add_test(NAME net_galactic_mp_coop_battle_contracts COMMAND net_galactic_live_driver_tests --coop)
add_test(NAME net_galactic_recovery_pacer_contracts COMMAND net_galactic_live_driver_tests --recovery-pacer)
set_tests_properties(net_galactic_recovery_pacer_contracts PROPERTIES TIMEOUT 300)
add_test(NAME net_galactic_recovery_base_contracts COMMAND net_galactic_live_driver_tests --recovery-base)
set_tests_properties(net_galactic_recovery_base_contracts PROPERTIES TIMEOUT 300)
add_test(NAME net_galactic_two_player_recovery_contracts COMMAND net_galactic_live_driver_tests --two-player)
set_tests_properties(net_galactic_two_player_recovery_contracts PROPERTIES TIMEOUT 600)
add_test(NAME net_galactic_two_player_short_cut_contracts COMMAND net_galactic_live_driver_tests --two-player-short-cut)
set_tests_properties(net_galactic_two_player_short_cut_contracts PROPERTIES TIMEOUT 900)
add_test(NAME net_galactic_two_player_busy_cut_contracts COMMAND net_galactic_live_driver_tests --two-player-busy-cut)
set_tests_properties(net_galactic_two_player_busy_cut_contracts PROPERTIES TIMEOUT 900)
add_test(NAME net_galactic_two_player_hold_contracts COMMAND net_galactic_live_driver_tests --two-player-hold)
set_tests_properties(net_galactic_two_player_hold_contracts PROPERTIES TIMEOUT 900)
add_test(NAME net_galactic_down_to_two_online_contracts COMMAND net_galactic_live_driver_tests --down-to-two online)
add_test(NAME net_galactic_down_to_two_lan_contracts COMMAND net_galactic_live_driver_tests --down-to-two lan)
set_tests_properties(net_galactic_down_to_two_online_contracts net_galactic_down_to_two_lan_contracts PROPERTIES TIMEOUT 900)
add_test(NAME net_galactic_seat_growth_online_contracts COMMAND net_galactic_live_driver_tests --seat-growth online)
add_test(NAME net_galactic_seat_growth_lan_contracts COMMAND net_galactic_live_driver_tests --seat-growth lan)
add_test(NAME net_galactic_forged_rows_contracts COMMAND net_galactic_live_driver_tests --forged-rows)
set_tests_properties(net_galactic_forged_rows_contracts PROPERTIES TIMEOUT 600)
add_test(NAME net_galactic_silent_votes_contracts COMMAND net_galactic_live_driver_tests --silent-votes)
set_tests_properties(net_galactic_silent_votes_contracts PROPERTIES TIMEOUT 600)
add_test(NAME net_galactic_excess_input_contracts COMMAND net_galactic_live_driver_tests --excess-input)
add_test(NAME net_galactic_fence_end_contracts COMMAND net_galactic_live_driver_tests --fence-end)
set_tests_properties(net_galactic_excess_input_contracts net_galactic_fence_end_contracts PROPERTIES TIMEOUT 600)
set_tests_properties(net_galactic_seat_growth_online_contracts net_galactic_seat_growth_lan_contracts PROPERTIES TIMEOUT 900)
set_tests_properties(net_galactic_mp_arbitration_contracts PROPERTIES TIMEOUT 180)
set_tests_properties(net_galactic_live_raid_contracts PROPERTIES TIMEOUT 120)
set_tests_properties(net_galactic_live_driver_contracts PROPERTIES TIMEOUT 600)

add_executable(net_galactic_lan_hud_tests galactic_lan_hud_tests.cpp)
target_include_directories(net_galactic_lan_hud_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src/galactic")
target_link_libraries(net_galactic_lan_hud_tests PRIVATE eawr::platform_net_galactic)
eawr_target_project_warnings(net_galactic_lan_hud_tests)
add_test(NAME net_galactic_lan_hud_contracts COMMAND net_galactic_lan_hud_tests)

add_executable(net_galactic_ability_travel_tests galactic_ability_travel_tests.cpp)
target_link_libraries(net_galactic_ability_travel_tests PRIVATE eawr::net_galactic eawr::platform)
eawr_target_project_warnings(net_galactic_ability_travel_tests)
add_test(NAME net_galactic_ability_travel_contracts COMMAND net_galactic_ability_travel_tests)
set_tests_properties(net_galactic_ability_travel_contracts PROPERTIES TIMEOUT 120)

# GPD-22: a land-tray drop (launch, land, marker in one boundary) applies identically on every lockstep peer.
add_executable(net_galactic_tray_landing_tests galactic_tray_landing_tests.cpp
    "${PROJECT_SOURCE_DIR}/apps/viewer/src/galactic/galaxy_view.cpp"
    "${PROJECT_SOURCE_DIR}/apps/viewer/src/galactic/galaxy_snapshot_stub.cpp")
target_link_libraries(net_galactic_tray_landing_tests PRIVATE eawr::net_galactic eawr::platform eawr::sim_galactic eawr::ui_model)
target_include_directories(net_galactic_tray_landing_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
eawr_target_project_warnings(net_galactic_tray_landing_tests)
add_test(NAME net_galactic_tray_landing_contracts COMMAND net_galactic_tray_landing_tests)
set_tests_properties(net_galactic_tray_landing_contracts PROPERTIES TIMEOUT 120)

# These cases require the optional networking provider. The standard Windows
# preset skips them; they run only where the provider is built.
set_property(TEST
    net_gns_dependency_smoke net_gns_introduced_paths net_gns_introduced_loopback net_gns_turn_permission
    net_gns_turn_silent net_gns_turn_nonce net_gns_turn_denied net_gns_turn_timeout net_gns_turn_relay_only_host
    net_gns_turn_relay_only_guest net_gns_mesh_paths net_gns_lobby_retry
    net_gns_mesh_twice net_gns_mesh_twice_late net_gns_mesh_gave_up gns_mesh_nine_process
    net_gns_mesh_handover net_gns_mesh_handover_faults net_gns_mesh_handover_refused
    net_gns_mesh_handover_empty net_gns_mesh_handover_early net_gns_mesh_handover_host_gone
    net_gns_transport_contracts net_gns_turn_refusal_contracts
    net_gns_setup_contracts net_gns_lockstep_contracts net_gns_desync_contracts
    APPEND PROPERTY LABELS optional-gns)

# STUN list derivation for online games: header-only, no GNS needed.
add_executable(net_gns_stun_list_tests gns_stun_list_tests.cpp)
target_include_directories(net_gns_stun_list_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/net")
target_link_libraries(net_gns_stun_list_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_gns_stun_list_tests)
add_test(NAME net_gns_stun_list_contracts COMMAND net_gns_stun_list_tests)

# Match chat service (owner GO 12-02): host-ordered out-of-sim chat, history gap recovery, limits, determinism with chat traffic.
add_executable(net_match_chat_tests match_chat_tests.cpp)
target_link_libraries(net_match_chat_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_match_chat_tests)
add_test(NAME net_match_chat_contracts COMMAND net_match_chat_tests)
add_executable(net_match_chat_hub_tests match_chat_hub_tests.cpp)
target_link_libraries(net_match_chat_hub_tests PRIVATE eawr::net)
eawr_target_project_warnings(net_match_chat_hub_tests)
add_test(NAME net_match_chat_hub_contracts COMMAND net_match_chat_hub_tests)
add_executable(net_match_chat_wiring_tests match_chat_wiring_tests.cpp)
target_include_directories(net_match_chat_wiring_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/viewer/src")
target_link_libraries(net_match_chat_wiring_tests PRIVATE eawr::platform_net eawr::platform_net_galactic eawr::net_galactic eawr::net eawr::platform eawr::skirmish eawr::ui_model eawr::scene)
eawr_target_project_warnings(net_match_chat_wiring_tests)
add_test(NAME net_match_chat_wiring_contracts COMMAND net_match_chat_wiring_tests)
eawr_label_tests()
eawr_verify_script_hash_reuse_tests()

# Left out of the hosted macOS job (docs/macos-testing.md): these skip with exit code 77 where the host has no GameNetworkingSockets,
# installed mod or game data, and the job requires every skip to print its reason in the form "skipped: <reason>".
foreach(eawr_hosted_unavailable_test
    gns_mesh_nine_process
    net_gc_9640_rtt_100
    net_gc_9640_rtt_150
    net_gc_9640_rtt_250
    net_gc_9640_rtt_50
    net_gns_campaign_wan_timing
    net_gns_checkpoint_slow_frame
    net_gns_checkpoint_threaded
    net_gns_checkpoint_timing
    net_gns_deferred_compare_wan
    net_gns_dependency_smoke
    net_gns_desync_contracts
    net_gns_hash_interval_wan
    net_gns_introduced_loopback
    net_gns_introduced_paths
    net_gns_lobby_retry
    net_gns_lockstep_contracts
    net_gns_mesh_attempt_twice
    net_gns_mesh_bulk
    net_gns_mesh_gave_up
    net_gns_mesh_handover
    net_gns_mesh_handover_early
    net_gns_mesh_handover_empty
    net_gns_mesh_handover_faults
    net_gns_mesh_handover_host_gone
    net_gns_mesh_handover_refused
    net_gns_mesh_hold_expired
    net_gns_mesh_paths
    net_gns_mesh_twice
    net_gns_mesh_twice_late
    net_gns_send_rate_forwarding
    net_gns_setup_contracts
    net_gns_skirmish_service_continuous
    net_gns_skirmish_service_tick
    net_gns_transport_contracts
    net_gns_turn_denied
    net_gns_turn_nonce
    net_gns_turn_permission
    net_gns_turn_refusal_contracts
    net_gns_turn_relay_only_guest
    net_gns_turn_relay_only_host
    net_gns_turn_silent
    net_gns_turn_timeout
    net_gns_wan_bulk
    net_gns_wan_bulk_20mbit
    net_gns_wan_bulk_20mbit_base
    net_gns_wan_lockstep
    net_gns_wan_rate_probe
    net_gns_wan_save_transfer
    net_gns_wan_save_transfer_13mb
    net_gns_wan_save_transfer_three_guests
    net_gns_wan_zero_loss
    )
    if(TEST ${eawr_hosted_unavailable_test})
        set_property(TEST ${eawr_hosted_unavailable_test} APPEND PROPERTY LABELS hosted-unavailable)
    endif()
endforeach()
