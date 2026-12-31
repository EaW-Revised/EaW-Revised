# macOS preview testing

The unsigned Apple Silicon preview is an experimental project runner, not a signed release or a Godot export template. It uses the pinned patched universal editor with an arm64 viewer extension. The CI artifact is named `macos-arm64-unsigned-preview` on a successful public CI run; download it from that run's Artifacts section and extract the zip with the system Archive Utility or `ditto -x -k` so executable permissions are retained. The artifact contains no game data.

The preview requires macOS 14 or newer, Apple Silicon, and a legally obtained Forces of Corruption installation. The files must be the Windows release ([build.md](build.md#macos-apple-silicon-experimental)). The app looks in your Steam libraries and asks for the folder that contains both `GameData` and `corruption` when it finds none; it remembers the answer. From Terminal:

```sh
/path/to/EAWR.app/Contents/MacOS/EAWR --game-root "/path/to/Star Wars Empire at War"
```

An app with Revised Launcher opens that first; `Contents/MacOS/EAWR` always starts the game directly. `--choose-game` asks again, `--help` lists the other options. The app's settings, saves and logs are in `~/Library/Application Support/Godot/app_userdata/EAWR Viewer`; `launcher/launcher.log` there says what the launcher did.

A release's download (`eaw-revised-<version>-macos-arm64.zip`, [releasing.md](releasing.md#the-mac-app)) is the same app with the mod manager, the movie decoder and the Revised layer (in `Contents/Resources/Revised`); nobody has tested it on a Mac.

The app has an ad hoc signature only: no Apple Developer ID, not notarized. The packager seals the finished app (`codesign --sign -`), and the public CI checks the unpacked zip with `codesign --verify --deep --strict` and prints Gatekeeper's answer (`spctl`), which is a refusal without a Developer ID. CI starts the app without game data, so after playing run `codesign --verify --deep --strict --verbose=2 /path/to/EAWR.app` and report any line about a changed or added file: the app must not write into itself. macOS may refuse to open it; use the macOS security controls for an app you have chosen to trust. Do not treat this preview as a signed release. The zip carries the player's own steps beside the app ([readme-macos-app.md](../tools/release/readme-macos-app.md)).

The packager refuses a launcher, mods service, load check or viewer extension that is not arm64, loads a library from outside the system (a Homebrew libc++, say) or needs a macOS newer than 14.0, so build them with `/usr/bin/clang` and `-DCMAKE_OSX_DEPLOYMENT_TARGET=14.0`.

An app packaged with `--movie-decoder` plays the game's movies (logos, holograms, story movies) with the [movie decoder](../third_party/ffmpeg/README.md): its four libraries are in `Contents/Resources/project/bin` beside the viewer's own, the FFmpeg licences, build commands and source offer under `Contents/Resources/licenses/ffmpeg` and FFmpeg's source archive under `Contents/Resources/sources`. Without it the app plays only movies converted before. The log line `EAWR movies:` names the decoder's version, or why it is missing. Like the viewer's library and the engine, the decoder libraries carry only the ad hoc signature of the linker, which the packager checks; a downloaded app needs the same security step as above for all of them. The CI artifact has no movie decoder.

Check that the front end opens, locates the game data, presents readable text, accepts mouse and keyboard input, and can enter and leave a small battle. Record the CI run, macOS version, Mac model, installation path arrangement, reproduction steps and any log or crash report. Do not attach retail assets. The CI packaging step checks the pinned engine hash and runs a headless project import and smoke; it does not verify graphics, audio, input, Finder launch, installation, performance, signing, notarization, or real gameplay. Report those separately from the headless result.

LAN play from the app needs the Local Network permission of macOS 15 and newer: an app asks before its first outgoing connection or broadcast on the local network, and its Info.plist carries the text of that question (`NSLocalNetworkUsageDescription`). Programs started from Terminal or over SSH are exempt (Apple TN3179), so a LAN test started that way does not cover it: start the app from Finder, host or join a LAN game, and record the question's wording and what happens after Allow and after Don't Allow.

## Tests excluded from hosted macOS CI

The hosted job has no installed game data. It excludes the following CTest names because they carry the `game-data` label; `installed_replay_recording` also carries `installed-required`. This inventory was generated from an arm64 Darwin-configured CTest catalog; the hosted job checks the actual configured list against it and fails if it changes. Other CTest skip results are reported by CTest and are not part of this label exclusion.

- `compiled_scripts_stock`
- `foc_ai_player_stream_profile`
- `foc_ai_player_stream_reference`
- `foc_ai_player_stream_restore`
- `foc_ai_serial_breakdown`
- `foc_ai_serial_profile`
- `foc_ai_station_pace`
- `foc_ai_tier2_buys`
- `foc_capital_avoidance`
- `foc_tactical_native_continuation`
- `galactic_ability_advisor`
- `galactic_ai_campaign_digest_mature_adoptK`
- `galactic_ai_campaign_digest_mature_late`
- `galactic_ai_campaign_digest_mature_reference`
- `galactic_ai_campaign_digest_mature_stock`
- `galactic_ai_campaign_late_inline_equality`
- `galactic_ai_campaign_policy_equality_stock`
- `galactic_ai_campaign_preparation_stock`
- `galactic_ai_campaign_release_stock`
- `galactic_ai_composed_state_stock`
- `galactic_ai_control_switch_stock`
- `galactic_ai_corruption_stock`
- `galactic_ai_digest_benchmark_stock`
- `galactic_ai_economy_tokens_stock`
- `galactic_ai_execution_stock`
- `galactic_ai_freestore_movement_stock`
- `galactic_ai_freestore_stock`
- `galactic_ai_frontier_stock`
- `galactic_ai_hash_baseline_diagnostic`
- `galactic_ai_lifecycle_loading_stock`
- `galactic_ai_live_performance_stock`
- `galactic_ai_live_production_stock`
- `galactic_ai_lua_fault_stock`
- `galactic_ai_markup_drift_stock`
- `galactic_ai_markup_stock`
- `galactic_ai_movement_stock`
- `galactic_ai_plan_loading_stock`
- `galactic_ai_prepared_stealth_stock`
- `galactic_ai_production_lane_stock`
- `galactic_ai_refused_offer_resume_stock`
- `galactic_ai_runtime_start_stock`
- `galactic_ai_s9_retail600_stock`
- `galactic_ai_save_cycles_w4`
- `galactic_ai_save_growth_w1`
- `galactic_ai_save_growth_w4`
- `galactic_ai_selector_normal_stock`
- `galactic_ai_selector_stock`
- `galactic_ai_session_lines_resume_stock`
- `galactic_ai_synchronized_day_adopt1`
- `galactic_ai_synchronized_day_adoptK`
- `galactic_ai_synchronized_day_late`
- `galactic_ai_synchronized_day_reference`
- `galactic_ai_synchronized_day_stock`
- `galactic_ai_tick_profile`
- `galactic_ai_tick_profile_human_encounter`
- `galactic_ai_tick_profile_raw_steady`
- `galactic_ai_tick_profile_sweep`
- `galactic_ai_underworld_day_raw`
- `galactic_ai_underworld_day_raw_late`
- `galactic_ai_underworld_day_reference`
- `galactic_ai_underworld_day_remake_late`
- `galactic_ai_underworld_day_remake_late_head`
- `galactic_ai_underworld_day_stock`
- `galactic_ai_underworld_day_workers`
- `galactic_ai_usability_stock`
- `galactic_authored_protection_source_live_stock`
- `galactic_base_power_remake_chain`
- `galactic_base_power_stock`
- `galactic_battle_end_remake_chain`
- `galactic_black_market_stock`
- `galactic_build_list_check_bfc`
- `galactic_build_list_check_raw`
- `galactic_build_list_check_remake`
- `galactic_build_list_check_stock`
- `galactic_build_list_gap_data`
- `galactic_build_list_required_planets`
- `galactic_campaign_scoring_stock`
- `galactic_campaign_seed_stock`
- `galactic_capture_build_list_empire_stock`
- `galactic_capture_build_list_rebel_stock`
- `galactic_capture_build_list_renamed_stock`
- `galactic_coop_native_ai_restore_live_stock`
- `galactic_coop_native_ai_restore_stock`
- `galactic_coop_victory_r1`
- `galactic_corruption_actor_matrix_raw`
- `galactic_corruption_actor_matrix_stock`
- `galactic_corruption_cancel_stock`
- `galactic_corruption_mod_proof_bfc`
- `galactic_corruption_mod_proof_raw_chain`
- `galactic_corruption_mod_proof_raw_info`
- `galactic_corruption_mod_proof_raw_own`
- `galactic_corruption_mod_proof_remake`
- `galactic_economy_corruption_stock`
- `galactic_exchange_encode_stock`
- `galactic_guard_load_notes_stock`
- `galactic_live_battle_ai_native_off`
- `galactic_live_battle_ai_native_on`
- `galactic_mp_all_stock_protection_live`
- `galactic_mp_heroes_protection_live_stock`
- `galactic_mp_heroes_tarkin_stock`
- `galactic_mp_sandbox_start_stock_Clusters`
- `galactic_mp_sandbox_start_stock_Equal_Footing`
- `galactic_mp_sandbox_start_stock_Gateways`
- `galactic_mp_sandbox_start_stock_Heart_Of_The_Maw`
- `galactic_mp_sandbox_start_stock_Origin`
- `galactic_mp_sandbox_start_stock_Rim_Worlds`
- `galactic_mp_sandbox_start_stock_ambient_only`
- `galactic_native_ai_restore_matrix_stock`
- `galactic_notice_text`
- `galactic_object_script_census_stock`
- `galactic_orbit_census_remake`
- `galactic_orbit_workers_remake`
- `galactic_orbital_pay_remake`
- `galactic_origin_starbase_stock`
- `galactic_planet_ruins_stock`
- `galactic_prepared_ahead_stock`
- `galactic_production_domain_stock`
- `galactic_production_load_notes_stock`
- `galactic_raid_live_raw`
- `galactic_raid_live_stock`
- `galactic_remake_save_probe`
- `galactic_removal_authoring_stock`
- `galactic_retail_production_numbers_stock`
- `galactic_scene_faction_colours_stock`
- `galactic_scene_planet_defaults_stock`
- `galactic_solo_protection_sources_live_stock`
- `galactic_space_corruption_mission_stock`
- `galactic_space_entry_stand_ins_remake`
- `galactic_start_owners_stock`
- `galactic_steal_drop_stock`
- `galactic_steal_offers_stock`
- `galactic_story_battle_change_owner_stock`
- `galactic_story_battle_stock`
- `galactic_story_battle_stock_kessel`
- `galactic_story_bespin_piracy_stock`
- `galactic_story_black_market_stock`
- `galactic_story_engine_stock`
- `galactic_story_installed_type_names`
- `galactic_story_load_campaign_stock`
- `galactic_story_m12_end_stock`
- `galactic_story_mandalore_piracy_stock`
- `galactic_story_planet_faction_stock`
- `galactic_story_sandbox_objectives_stock`
- `galactic_story_sleep_stock`
- `galactic_story_tutorial_piracy_stock`
- `galactic_story_without_ai_stock`
- `galactic_structure_slots_stock`
- `galactic_tactical_return_stock`
- `galactic_type_installed_contracts`
- `galactic_uninvolved_conflict_ui_stock`
- `galactic_unresolved_location`
- `galactic_unscouted_intel_stock`
- `game_data_rules_stock`
- `installed_replay_recording`
- `land_ai_pad_build_stock`
- `land_ai_plan_audit`
- `land_combat_stock_map`
- `land_factory_buy_stock`
- `land_fog_stock_maps`
- `land_grenade_stock_arc`
- `land_m1_contact_orders`
- `land_object_script_stock`
- `land_order_measure_stock`
- `land_order_sample_stock`
- `land_pad_approach_stock`
- `land_path_battery_capture_point`
- `land_path_battery_endor_darth_team`
- `land_path_battery_endor_imperial_armor_group`
- `land_path_battery_endor_imperial_heavy_assault_company`
- `land_path_battery_endor_imperial_heavy_scout_squad`
- `land_path_battery_endor_imperial_light_scout_squad`
- `land_path_battery_endor_imperial_stormtrooper_squad`
- `land_path_battery_naboo_darth_team`
- `land_path_battery_naboo_imperial_armor_group`
- `land_path_battery_naboo_imperial_heavy_assault_company`
- `land_path_battery_naboo_imperial_heavy_scout_squad`
- `land_path_battery_naboo_imperial_light_scout_squad`
- `land_path_battery_naboo_imperial_stormtrooper_squad`
- `land_path_battery_smoke`
- `land_path_battery_tatooine_darth_team`
- `land_path_battery_tatooine_imperial_armor_group`
- `land_path_battery_tatooine_imperial_heavy_assault_company`
- `land_path_battery_tatooine_imperial_heavy_scout_squad`
- `land_path_battery_tatooine_imperial_light_scout_squad`
- `land_path_battery_tatooine_imperial_stormtrooper_squad`
- `land_path_group_endor`
- `land_path_group_naboo`
- `land_path_group_tatooine`
- `land_path_stock_maps`
- `land_scout_corner_orders`
- `land_session_stock_map`
- `land_start_stock_endor`
- `land_start_stock_maps`
- `land_start_stock_vehicles`
- `land_terrain_stock_maps`
- `land_thrown_bomb_stock`
- `land_torpedo_stock_path`
- `land_walker_stock_map`
- `legacy_unset_texture_scan_stock`
- `net_galactic_lobby_mod_versus_bfc`
- `net_galactic_lobby_mod_versus_raw`
- `net_galactic_lobby_restore_fixture_v039`
- `net_galactic_lobby_restore_timing`
- `net_galactic_lobby_restore_timing_4`
- `net_galactic_lobby_resume_left_player`
- `net_galactic_lobby_untagged_story_raw`
- `net_galactic_lobby_untagged_story_remake`
- `net_saved_battle_prepare_installed_contracts`
- `net_skirmish_prepared_ahead_installed_contracts`
- `release_rules_whole_game_stock`
- `scene_inventory_drift_eaw_game_data`
- `scene_inventory_drift_foc_game_data`
- `shader_route_census_game_data`
- `shader_route_corpus_game_data`
- `sim_headless_skirmish_installed_contract`
- `skirmish_save_continue_installed`
- `skirmish_start_installed_contracts`
- `tactical_deploy_squad_installed`
- `tactical_deploy_squad_mod`
- `tactical_lucky_shot_installed`
- `ui_movie_library_game_data`
- `unit_ability_lists_stock`
- `unit_fire_bones_installed`
- `unit_formation_deceleration_installed_contracts`
- `unit_model_facts_installed_contracts`
- `unit_script_named_stock`
- `unit_simulation_model_installed_contracts`
- `unit_tables_installed_contracts`
- `unit_tables_name_index_gc_stock`
- `unit_tables_name_index_stock`
- `xml_installed_ml24_contracts`

## Wall-clock tests excluded from hosted macOS CI

One more test is left out of the hosted macOS job because it carries the `hosted-wall-clock` label: it counts progress inside a wall-clock budget that the hosted Apple runner misses (seen on 2026-12-14; it passes on the Linux and Windows jobs). `net_viewer_lan_contracts` runs a three-peer deadline step inside a time budget (68 s on the hosted runner). It needs a real timing fix, not a wider budget.

- `net_viewer_lan_contracts`

## Tests excluded because their skip has no reason line

The hosted job requires every skipped test to print a reason ("skipped: ..."). These tests carry the `hosted-unavailable` label: on the hosted Apple runner they skip with exit code 77 (no GameNetworkingSockets in the macOS build, no installed mod or game data) without a matching reason line, so the job leaves them out. Giving each skip a reason line, or building GameNetworkingSockets on macOS, retires an entry.

- `gns_mesh_nine_process`
- `net_gc_9640_rtt_100`
- `net_gc_9640_rtt_150`
- `net_gc_9640_rtt_250`
- `net_gc_9640_rtt_50`
- `net_gns_campaign_wan_timing`
- `net_gns_checkpoint_slow_frame`
- `net_gns_checkpoint_threaded`
- `net_gns_checkpoint_timing`
- `net_gns_deferred_compare_wan`
- `net_gns_dependency_smoke`
- `net_gns_desync_contracts`
- `net_gns_hash_interval_wan`
- `net_gns_introduced_loopback`
- `net_gns_introduced_paths`
- `net_gns_lobby_retry`
- `net_gns_lockstep_contracts`
- `net_gns_mesh_attempt_twice`
- `net_gns_mesh_bulk`
- `net_gns_mesh_gave_up`
- `net_gns_mesh_handover`
- `net_gns_mesh_handover_early`
- `net_gns_mesh_handover_empty`
- `net_gns_mesh_handover_faults`
- `net_gns_mesh_handover_host_gone`
- `net_gns_mesh_handover_refused`
- `net_gns_mesh_hold_expired`
- `net_gns_mesh_paths`
- `net_gns_mesh_twice`
- `net_gns_mesh_twice_late`
- `net_gns_setup_contracts`
- `net_gns_skirmish_service_continuous`
- `net_gns_skirmish_service_tick`
- `net_gns_transport_contracts`
- `net_gns_turn_denied`
- `net_gns_turn_nonce`
- `net_gns_turn_permission`
- `net_gns_turn_refusal_contracts`
- `net_gns_turn_relay_only_guest`
- `net_gns_turn_relay_only_host`
- `net_gns_turn_silent`
- `net_gns_turn_timeout`
- `net_gns_wan_bulk`
- `net_gns_wan_bulk_20mbit`
- `net_gns_wan_bulk_20mbit_base`
- `net_gns_wan_lockstep`
- `net_gns_wan_rate_probe`
- `net_gns_wan_save_transfer`
- `net_gns_wan_save_transfer_13mb`
- `net_gns_wan_save_transfer_three_guests`
- `net_gns_wan_zero_loss`
- `ui_gc_shell_textures_mod_1129810972`
- `ui_gc_shell_textures_mod_1145741406`
- `ui_gc_shell_textures_mod_1770851727`
- `ui_gc_shell_textures_mod_2712013423`
- `unit_ability_lists_remake`
- `unit_script_named_mod`
- `unit_tables_name_index_gc_mod`
- `unit_tables_name_index_mod`
