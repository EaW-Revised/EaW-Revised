#include "eawr/core/json_text.hpp"
#include "eawr/presentation/ui/production.hpp"
#include "viewer_path.hpp"
#include "map_mode_internal.hpp"
#include "frame_diag.hpp"
#include "diag_hub_host.hpp"
#include "land_battle_camera.hpp"
#include "startup_trace.hpp"
#include "gpu_memory_trace.hpp"
#include "render_profile_viewport.hpp"
#include "shader_activation_owner.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace eawr::presentation::godot_backend {
namespace map_mode_detail {

[[nodiscard]] std::string json(const std::string_view value) {
    return eawr::core::json_quote(value);
}

} // namespace map_mode_detail

std::optional<int> MapMode::State::finish() {
    completed = true;
    release_particles();
    const bool lit = policy != lighting::Policy::off;
    if (particles && !particles->placements().empty()) {
        const auto effects_off = captures.find("effects_off");
        const auto configured = captures.find(configured_frame());
        if (effects_off != captures.end() && configured != captures.end()) {
            particle_evidence_verified = verify_particles(configured->second, effects_off->second);
        } else if (std::any_of(particles->placements().begin(), particles->placements().end(),
                [](const ParticlePlacement& p) { return p.status == "drawn"; })) {
            failure = "map particle effects-off comparison capture is missing";
        }
    }
    const auto unshadowed = captures.find(shadows ? "shadows_off" : configured_frame());
    if (populate) {
        const auto terrain_only = captures.find("terrain_only");
        if (unshadowed == captures.end() || terrain_only == captures.end()) {
            failure = "populated comparison captures are missing";
            static_cast<void>(write_report());
            return 2;
        }
        terrain_only_capture_hash = capture_hashes["terrain_only"];
        unit_evidence_verified = verify_units(unshadowed->second, terrain_only->second);
    }
    if (fog) {
        if (shadows) shadow_evidence_status = "not_attributable_with_fog";
        if (lit) policy_evidence_status = "not_attributable_with_fog";
    } else {
        if (shadows) measure_shadows();
        if (lit) measure_policies();
    }
    bool passed = evidence_verified;
    if (map_camera_selftest) {
        passed = passed && map_camera_checks.size() == map_camera_selftest_check_count
            && std::all_of(map_camera_checks.begin(), map_camera_checks.end(),
                [](const auto& entry) { return entry.second; });
        if (!passed && failure.empty()) failure = "map camera graphical selftest failed";
    }
    if (map_free_selftest) {
        const bool free_checks = !map_free_checks.empty()
            && std::all_of(map_free_checks.begin(), map_free_checks.end(),
                [](const auto& entry) { return entry.second; });
        passed = passed && free_checks;
        if (!free_checks && failure.empty()) failure = "map free camera graphical selftest failed";
    }
    if (populate) passed = passed && unit_evidence_verified;
    if (particles && particles->frames() != 0) passed = passed && particle_evidence_verified
        && !particles->failed() && particle_rids_after_release == 0
        && particle_resources_after_release == 0;
    if (!fog && shadows && shadow_evidence_status == "failed") {
        passed = false;
        if (failure.empty()) failure = "shadowed regions are not darker than with shadows off";
    }
    if (!fog && shadows && populate && shadow_evidence_status == "not_requested") passed = false;
    if (!fog && lit && policy_evidence_status != "verified") {
        passed = false;
        if (failure.empty()) failure = "sh and hemisphere terrain shading is degenerate or identical";
    }
    status = passed ? (map_camera_selftest ? "map_camera_selftest_passed" : "map_render_passed") : "failed";
    if (!write_report()) return 2;
    return passed ? 0 : 2;
}

// The per-record owner block of --eawr-map-effect-animation idle: which owner
// drives the record, the clip's provenance and status, and the lifecycle
// counters and events. The mesh still draws the bind pose.
bool MapMode::State::write_report() const {
    FrameDiag::instance().write_files();
    if (options.report_path.empty()) return true;
    std::error_code error;
    const std::filesystem::path parent = options.report_path.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, error);
    if (error) return false;
    std::ofstream output(options.report_path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    const BackendInfo backend = renderer
        ? renderer->backend_info() : BackendInfo{"Godot 4.7.2-stable", "headless", {}, {}, {}};
    const double frames = static_cast<double>(options.timed_frames);
    const double milliseconds = timed_seconds > 0.0 ? (timed_seconds * 1000.0) / frames : 0.0;
    std::uint64_t particle_allocation{};
    std::uint64_t particle_live_at_capture{};
    if (particles) {
        for (const ParticlePlacement& placement : particles->placements()) {
            particle_allocation += placement.capacity;
            particle_live_at_capture += placement.stats.particles;
        }
    }
    output << "{\n  \"schema_version\": 1,\n"
        << "  \"story_controls_locked\": " << (story_controls_locked ? "true" : "false") << ",\n"
        << "  \"game_menu_open\": " << (menu_open ? "true" : "false") << ",\n"
        << "  \"game_menu_opens\": " << game_menu_opens << ",\n"
        << "  \"mode\": \"map\",\n"
        << "  \"status\": " << json(status) << ",\n"
        << "  \"failure\": " << json(failure) << ",\n"
        << "  \"backend\": {\"engine\": " << json(backend.engine)
        << ", \"rendering_method\": " << json(backend.rendering_method)
        << ", \"adapter_vendor\": " << json(backend.adapter_vendor)
        << ", \"adapter_name\": " << json(backend.adapter_name)
        << ", \"driver_api\": " << json(backend.driver_api) << "},\n"
        << "  \"render_profile\": " << render_profile_report() << ",\n"
        << "  \"profile\": " << json(profile) << ",\n  \"layers\": [";
    for (std::size_t index = 0; index < layers.size(); ++index) {
        if (index != 0) output << ", ";
        output << json(layers[index]);
    }
    output << "],\n  \"map\": {\"logical_path\": " << json(options.map_path)
        << ", \"sha256\": " << json(map_hash)
        << ", \"kind\": " << json(map_kind)
        << ", \"semantic_complete\": " << (semantic_complete ? "true" : "false") << "},\n";
    if (land_population && live_session) {
        output << "  \"land_live\": {\"locomotion\":\"authored\",\"external_inputs\":\"unverified\",\"pose_trace\":[";
        for (std::size_t i = 0; i < land_pose_trace.size(); ++i) { if (i) output << ","; output << land_pose_trace[i]; }
        output << "],\"landing_trace\":[";
        for (std::size_t i = 0; i < land_landing_trace.size(); ++i) { if (i) output << ","; output << land_landing_trace[i]; }
        output << "],\"transport_last_submitted_tick\":";
        if (land_transport_last_submitted_tick) output << *land_transport_last_submitted_tick;
        else output << "null";
        output << ",\"pad_trace\":[";
        for (std::size_t i = 0; i < land_pad_trace.size(); ++i) { if (i) output << ","; output << land_pad_trace[i]; }
        output << "],\"deploy_zone_frames\":" << land_deploy_zone_frames << ",\"deploy_zone_rings\":" << land_deploy_zone_rings
               << ",\"deploy_zone\":" << (land_deploy_zones ? land_deploy_zones->report() : std::string("null"))
               << ",\"deploy_rings\":[";
        const auto rings = live_session->land_deploy_rings();
        for (std::size_t i = 0; i < rings.size(); ++i)
            output << (i ? "," : "") << "{\"x\":" << rings[i].x << ",\"y\":" << rings[i].y << ",\"radius\":" << rings[i].radius << "}";
        std::size_t own_instances = 0;
        if (const auto& frame_data = live_session->battle_frame(); frame_data.latest)
            for (const auto& instance : frame_data.latest->instances()) if (instance.owner == live_session->local_player()) ++own_instances;
        output << "],\"own_instances\":" << own_instances << ",\"landed_bound\":" << live_session->land_landed_bound()
               << ",\"reinforcement_refusal\":";
        if (const auto& refusal = live_session->reinforcement_refusal())
            output << "{\"reason\":" << static_cast<int>(refusal->reason) << ",\"tick\":" << refusal->tick << ",\"label\":"
                   << json(std::string(presentation::ui::reinforcement_refusal_label(refusal->reason))) << "}";
        else output << "null";
        // Check the final submitted model pieces independently of the pick list and pose trace.
        if (snapshot) {
            std::set<sim::EntityId> submitted;
            for (const auto& piece : snapshot->instances()) submitted.insert(piece.entity_id);
            output << ",\"submitted_start_members\":[";
            bool first = true;
            const auto& ships = live_session->placed_ships();
            for (std::size_t ship = 0; ship < ships.size(); ++ship) {
                if (!ships[ship].land_motion || ships[ship].launch_slot) continue;
                const auto pieces = land_population->live_ship_entities(ship);
                if (std::none_of(pieces.begin(), pieces.end(), [&](auto id) { return submitted.contains(id); })) continue;
                output << (first ? "" : ",") << ships[ship].live_entity;
                first = false;
            }
            output << "],\"submitted_breakoffs\":[";
            first = true;
            const auto placed = land_population->placed_units();
            for (std::size_t ship = 0; ship < placed.size(); ++ship) {
                if (!placed[ship].breakoff) continue;
                const auto pieces = land_population->live_hull_entities(ship);
                if (std::none_of(pieces.begin(), pieces.end(), [&](auto id) { return submitted.contains(id); })) continue;
                output << (first ? "" : ",") << json(placed[ship].object_id);
                first = false;
            }
            output << "]";
        }
        if (land_fog && land_fog->source && renderer) {
            const auto bound = renderer->fog_status();
            output << ",\"fog_player\":" << land_fog->source->player
                   << ",\"fog_tick\":" << land_fog->source->tick
                   << ",\"fog_bound\":" << (bound.ready() ? "true" : "false")
                   << ",\"fog_consumers\":" << bound.attached_consumers;
            // Report only. Join the last submitted assets with the materials
            // actually on their mesh surfaces. Terrain and water have no
            // legacy variant. Publish aggregate tints only, never contacts.
            std::set<sim::AssetId> opaque;
            for (const auto& piece : renderer->submission_evidence())
                if (piece.pass == RenderPass::opaque) opaque.insert(piece.asset_id);
            std::map<std::string, std::size_t> prop_tints;
            std::size_t translated_scenery{}, translated_receivers{};
            for (const auto& consumer : renderer->fog_consumers()) {
                if (!opaque.contains(consumer.asset_id) || !consumer.attached || !consumer.surfaces
                    || consumer.surfaces_with_fog_material != consumer.surfaces) continue;
                const bool translated = renderer->translated_asset(consumer.asset_id);
                if (translated && consumer.translated_shadow_receiver) ++translated_receivers;
                if (!translated && consumer.fog_shader_code.find("eawr_land_fog_rgb") == std::string::npos) continue;
                for (const auto& [key, value] : consumer.fog_parameters) {
                    if (key != "eawr_land_fog_rgb") continue;
                    ++prop_tints[value];
                    if (translated) ++translated_scenery;
                }
            }
            if (renderer->shader_translation_enabled()) output << ",\"translated_opaque_prop_tints\":" << translated_scenery
                << ",\"translated_opaque_shadow_receivers\":" << translated_receivers;
            output << ",\"opaque_prop_fog_tints\":{";
            bool first = true;
            for (const auto& [tint, count] : prop_tints) {
                output << (first ? "" : ",") << json(tint) << ":" << count;
                first = false;
            }
            output << "}";
        }
        output << ",\"attack_clip_samples\":" << land_attack_samples
               << ",\"attack_idle_clip_samples\":" << land_attack_idle_samples << "},\n";
        live_session->write_report(output);
        land_population->write_report(output, "land_population");
        if (debris_props) debris_props->write_report(output);
        if (battle_audio) battle_audio->write_report(output);
        if (battle_effects) battle_effects->write_report(output);
        if (unit_emitters) unit_emitters->write_report(output);
        if (battle) { LandBattleCamera view(camera, map_camera.get()); battle->write_report(output, view); }
    }
    startup_trace.write(output);
    output << "  \"cpu_recipe_memory\":{\"phase\":\"report\",\"scope\":\"vector_capacity_excluding_strings_allocator_gpu\",\"retained\":";
    assets::write_retained_payload(output, renderer ? renderer->recipe_memory() : assets::RetainedPayload{});
    output << "},\n";
    gpu_memory_trace.write(output);
    if (hud) output << "  \"hud\": " << hud->report_json() << ",\n";
    output << "  \"perf_overlay\": " << perf_report_json() << ",\n";
    output << "  \"debug_draw\": " << debug_draw_json() << ",\n";
    output << "  \"frame_diag\": " << FrameDiag::instance().report_json() << ",\n";
    output << "  \"diag_hub\": " << DiagHubHost::instance().report_json() << ",\n";
    output << "  \"net_perf\": " << net_perf_json() << ",\n";
    write_report_scene(output);
    write_shader_activation_report(output, shader_receipt.get());
    write_shader_route_report(output, renderer.get());
    write_report_lighting(output);
    write_report_fog(output);
    write_report_population(output);
    write_report_effects(output, particle_allocation, particle_live_at_capture);
    write_report_camera(output);
    output << "  \"capture_identity\": {\"viewport\": {\"width\": " << camera.width
        << ", \"height\": " << camera.height << "}, \"png\": ";
    if (capture_size) output << "{\"width\": " << (*capture_size)[0] << ", \"height\": " << (*capture_size)[1] << '}';
    else output << "null";
    output << ", \"camera\": {\"projection\": \"perspective\""
        << ", \"position\": [" << camera.eye[0] << ", " << camera.eye[1] << ", " << camera.eye[2]
        << "], \"target\": [" << camera.target[0] << ", " << camera.target[1] << ", "
        << camera.target[2] << "], \"up\": [" << camera.up[0] << ", " << camera.up[1] << ", "
        << camera.up[2] << "], \"fov_degrees\": " << camera.vertical_fov_degrees
        << ", \"near\": " << camera.near_plane << ", \"far\": " << camera.far_plane << "}"
        << ", \"view\": " << json(camera_view) << ", \"view_cause\": " << json(camera_view_cause);
    if (tactical) {
        output << ", \"tactical\": {\"zoom\": " << tactical->zoom
            << ", \"yaw_degrees\": " << tactical->yaw_degrees
            << ", \"distance\": " << tactical->distance
            << ", \"pitch_degrees\": " << tactical->pitch_degrees
            << ", \"target_source\": [" << tactical->target_source[0] << ", " << tactical->target_source[1]
            << ", " << tactical->target_source[2] << "], \"target_origin\": " << json(tactical->target_origin)
            << ", \"tactical_xml_sha256\": " << json(tactical->tactical_xml_sha256) << '}';
    }
    output << "},\n"
        << "  \"frame_time\": {\"warmup_frames\": " << options.warmup_frames
        << ", \"timed_frames\": " << options.timed_frames
        << ", \"elapsed_seconds\": " << timed_seconds
        << ", \"milliseconds_per_frame\": " << milliseconds
        << ", \"vsync\": " << (benchmark ? "\"disabled\"" : "\"project_default\"") << "},\n"
        << "  \"evidence\": {\"capture_sha256\": " << json(capture_hash)
        << ", \"footprint_half_width\": " << footprint_half_width
        << ", \"footprint_half_height\": " << footprint_half_height
        << ", \"inside_footprint_coverage\": " << inside_coverage
        << ", \"outside_footprint_coverage\": " << outside_coverage
        << ", \"unlocked_changed_pixel_coverage\": " << unlocked_changed_pixel_coverage
        << ", \"unlocked_terminal_changed_pixels\": " << map_camera_terminal_changed_pixels
        << ", \"verified\": " << (evidence_verified ? "true" : "false") << "}\n}\n";
    output.close();
    return static_cast<bool>(output);
}

} // namespace eawr::presentation::godot_backend
