# macOS preview testing

The unsigned Apple Silicon preview is an experimental project runner, not a signed release or a Godot export template. It uses the pinned patched universal editor with an arm64 viewer extension. The CI artifact is named `macos-arm64-unsigned-preview` on a successful public CI run; download it from that run's Artifacts section and extract the zip with the system Archive Utility or `ditto -x -k` so executable permissions are retained. The artifact contains no game data.

The preview requires macOS 14 or newer, Apple Silicon, and a legally obtained Forces of Corruption installation. The app looks for the default Steam installation under `~/Library/Application Support/Steam/steamapps/common/Star Wars Empire at War`. For another location, start it from Terminal with the environment variable pointing to the folder containing both `GameData` and `corruption`:

```sh
EAWR_GAME_ROOT="/path/to/Star Wars Empire at War" /path/to/EAWR.app/Contents/MacOS/EAWR
```

The app is unsigned and has not been notarized. macOS may refuse to open it; use the macOS security controls for an app you have chosen to trust. Do not treat this preview as a signed release.

Check that the front end opens, locates the game data, presents readable text, accepts mouse and keyboard input, and can enter and leave a small battle. Record the CI run, macOS version, Mac model, installation path arrangement, reproduction steps and any log or crash report. Do not attach retail assets. The CI packaging step checks the pinned engine hash and runs a headless project import and smoke; it does not verify graphics, audio, input, Finder launch, installation, performance, signing, notarization, or real gameplay. Report those separately from the headless result.

## Tests excluded from hosted macOS CI

The hosted job has no installed game data. It excludes the following CTest names because they carry the `game-data` label; `installed_replay_recording` also carries `installed-required`. This inventory was generated from an arm64 Darwin-configured CTest catalog; the hosted job checks the actual configured list against it and fails if it changes. Other CTest skip results are reported by CTest and are not part of this label exclusion.

- `foc_ai_player_stream_profile`
- `foc_ai_player_stream_reference`
- `foc_ai_player_stream_restore`
- `foc_ai_serial_breakdown`
- `foc_ai_serial_profile`
- `foc_ai_station_pace`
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
- `galactic_ai_runtime_start_stock`
- `galactic_ai_s9_retail600_stock`
- `galactic_ai_save_cycles_w4`
- `galactic_ai_save_growth_w1`
- `galactic_ai_save_growth_w4`
- `galactic_ai_selector_normal_stock`
- `galactic_ai_selector_stock`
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
- `galactic_black_market_stock`
- `galactic_build_list_check_bfc`
- `galactic_build_list_check_raw`
- `galactic_build_list_check_remake`
- `galactic_build_list_check_stock`
- `galactic_build_list_gap_data`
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
- `galactic_production_domain_stock`
- `galactic_production_load_notes_stock`
- `galactic_raid_live_stock`
- `galactic_remake_save_probe`
- `galactic_removal_authoring_stock`
- `galactic_retail_production_numbers_stock`
- `galactic_scene_faction_colours_stock`
- `galactic_scene_planet_defaults_stock`
- `galactic_solo_protection_sources_live_stock`
- `galactic_space_corruption_mission_stock`
- `galactic_space_entry_stand_ins_remake`
- `galactic_steal_drop_stock`
- `galactic_steal_offers_stock`
- `galactic_story_battle_stock`
- `galactic_story_bespin_piracy_stock`
- `galactic_story_black_market_stock`
- `galactic_story_engine_stock`
- `galactic_story_installed_type_names`
- `galactic_story_load_campaign_stock`
- `galactic_story_planet_faction_stock`
- `galactic_story_sleep_stock`
- `galactic_story_without_ai_stock`
- `galactic_structure_slots_stock`
- `galactic_tactical_return_stock`
- `galactic_type_installed_contracts`
- `galactic_uninvolved_conflict_ui_stock`
- `galactic_unresolved_location`
- `galactic_unscouted_intel_stock`
- `installed_replay_recording`
- `land_ai_pad_build_stock`
- `land_ai_plan_audit`
- `land_combat_stock_map`
- `land_factory_buy_stock`
- `land_fog_stock_maps`
- `land_m1_contact_orders`
- `land_order_sample_stock`
- `land_pad_approach_stock`
- `land_path_stock_maps`
- `land_session_stock_map`
- `land_start_stock_maps`
- `land_terrain_stock_maps`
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
- `shader_route_census_game_data`
- `shader_route_corpus_game_data`
- `sim_headless_skirmish_installed_contract`
- `skirmish_save_continue_installed`
- `skirmish_start_installed_contracts`
- `tactical_deploy_squad_installed`
- `tactical_deploy_squad_mod`
- `tactical_lucky_shot_installed`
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

Two more tests are left out of the hosted macOS job because they carry the `hosted-wall-clock` label: each counts progress inside a wall-clock budget that the hosted Apple runner misses (seen on 2026-12-14; both pass on the Linux and Windows jobs). `net_viewer_lan_contracts` runs a three-peer deadline step inside a time budget (68 s on the hosted runner); `python_presentation_renderer_load_job` polls a closed gate more than five times inside the load budget. They need a real timing fix, not a wider budget.

- `net_viewer_lan_contracts`
- `python_presentation_renderer_load_job`
