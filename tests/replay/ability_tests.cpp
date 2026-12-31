#include "../support/self_test.hpp"
#include "ability_cases.hpp"

#include <cstdlib>
#include <iostream>
#include <string_view>

namespace ability_tests {
eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
} // namespace ability_tests

using namespace ability_tests;

int main(int argc, char* argv[]) {
    if (argc == 2 && std::string_view(argv[1]) == "--mod-loadability") {
        test_spawned_hero_abilities();
    test_space_spawned_object_abilities();
    test_overlapping_invulnerability();
        test_self_destruct();
        test_hero_beams();
        if (failures != 0) return EXIT_FAILURE;
        std::cout << "mod loadability ability contracts accepted\n";
        return EXIT_SUCCESS;
    }
    if (!eawr::testing::support_contract_self_test()) {
        std::cerr << "FAIL: shared check/require self-test\n";
        return 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--beams") {
        test_hero_beams();
        test_super_laser();
        test_super_laser_controls();
        test_leech_shields();
        test_leech_hit_saturation();
        test_beam_autofire();
        test_arriving_beam_autofire();
        test_departing_tractor_target();
        if (failures != 0) return EXIT_FAILURE;
        std::cout << "beam lifecycle contracts accepted\n";
        return EXIT_SUCCESS;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--stealth") {
        test_stealth_session();
        test_stealth_duration_modifiers();
        test_squadron_stealth();
        test_squadron_stealth_orders();
        if (failures != 0) return EXIT_FAILURE;
        std::cout << "stealth contracts accepted\n";
        return EXIT_SUCCESS;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--reveal-ping") {
        test_squadron_reveal_ping();
        test_ping_creates_game_object();
        test_self_destruct_creates_unit();
        test_cluster_bomb_and_reveal_ping();
        if (failures != 0) return EXIT_FAILURE;
        std::cout << "reveal ping contracts accepted\n";
        return EXIT_SUCCESS;
    }
    test_station_radar_and_named_locks();
    test_radar_lifecycle_work_budget();
    test_radar_enemy_admission_by_mode();
    test_skirmish_automatic_admission_by_mode();
    test_radar_initially_enabled_source_retains_list();
    test_replenished_radar_creation();
    test_hardpoint_dependencies();
    test_space_healing();
    test_passive_damage_aura();
    test_team_company_healing();
    test_neutral_marker_healing();
    test_passive_damage_edges();
    test_peacebringer_blast_session();
    test_deployment_abilities();
    test_lure();
    test_ability_armor();
    test_self_destruct_projectile_order();
    test_self_destruct();
    test_gui_name_is_no_handler_selector();
    test_corrupt_scatter();
    test_corrupt_systems();
    test_full_salvo();
    test_mode_entries();
    test_spread_out_space();
    test_rocket_attack();
    test_stealth_session();
    test_stealth_duration_modifiers();
    test_squadron_stealth();
    test_squadron_stealth_orders();
    test_leech_shields();
    test_leech_hit_saturation();
    test_redirect_blaster();
    test_absorb_blaster();
    test_targeted_autofire();
    test_laser_defence();
    test_projectile_defence_producers();
    test_skirmish_automatic_jammer_by_mode();
    test_nebula_exit_ready_once();
    test_sensor_jamming_time();
    test_jammer_presentation();
    test_projectile_defence_transaction();
    test_impact_shooter_bonus();
    test_fire_range_bonus();
    test_targeting_range_bonus();
    test_script_invulnerable();
    test_script_invulnerable_delivery();
    test_script_cannot_be_killed();
    test_script_despawn();
    test_script_despawn_whole();
    test_script_despawn_return_record();
    test_script_departure_squadron();
    test_script_despawn_cleanup();
    test_script_hold_fire();
    test_script_layering();
    test_script_hide_arrival_show();
    test_script_hyperspace_delay_hold();
    test_script_creation_reference();
    test_debug_creation_without_ledger();
    test_console_spawn_identity();
    test_spawn_unit_open_position();
    test_script_change_owner();
    test_script_change_owner_edges();
    test_script_recharge();
    test_script_hold_fire_beam();
    test_script_teleport();
    test_script_teleport_marker_facing();
    test_script_teleport_layer_height();
    test_script_teleport_squadron_hold();
    test_hero_environment_damage_routing();
    test_hero_damage_after_escorts_die();
    test_hero_wingmen();
    test_spawned_hero_abilities();
        test_space_spawned_object_abilities();
        test_overlapping_invulnerability();
    test_buzz_team_request();
    test_buzz_solo_craft();
    test_departing_buzz_source();
    test_buzz_droids();
    test_hostile_buzz_droids();
    test_hero_beams();
    test_super_laser();
    test_super_laser_controls();
    test_beam_autofire();
    test_concentrate_autofire();
    test_arriving_beam_autofire();
    test_departing_tractor_target();
    test_banked_ability_geometry();
    test_hunt_destinations();
    test_hunt_ship_order();
    test_hunt_session();
    test_names_and_validation();
    test_hero_damage_modes();
    test_nested_special_handlers();
    test_concentrate_fire();
    test_concentrate_damage();
    test_concentrate_effect_total_order();
    test_concentrate_sparse_lifecycle();
    test_timers();
    test_multipliers();
    test_damage_ability_limits();
    test_turbo_session();
    test_instant_recharge();
    test_expiry_snapshot_keeps_timed_duration();
    test_end_causes();
    test_plan_signals();
    test_defend_stand_in();
    test_defend_ends_without_shield();
    test_engine_loss_ends_speed_modes();
    test_autofire_rules();
    test_rejections();
    test_launched_squadron_sfoils();
    test_created_squadron_autofire();
    test_player_autofire_preference();
    test_barrage_proxy_and_override();
    test_cluster_bomb_and_reveal_ping();
    test_squadron_reveal_ping();
    test_ping_creates_game_object();
    test_self_destruct_creates_unit();
    test_mc30_object_script();
    test_mc30_proximity_sample();
    if (failures != 0) {
        std::cerr << failures << " ability contract failure(s)\n";
        return 1;
    }
    std::cout << "ability contracts passed\n";
    return 0;
}
