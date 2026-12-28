#include "eawr/core/json_text.hpp"
#include "unit_emitters.hpp"

#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/particles/map_attachment_owner.hpp"
#include "eawr/presentation/particles/map_effect_plan.hpp"
#include "eawr/presentation/particles/prewarmed_capacity.hpp"
#include "eawr/presentation/particles/proxy_binding.hpp"
#include "eawr/presentation/space/debris.hpp"
#include "eawr/presentation/live/live_units.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

#include "unit_emitters_internal.hpp"

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace tactical = sim::tactical;
using namespace unit_emitters_detail;

namespace {

[[nodiscard]] std::string json(const std::string_view text) {
    return eawr::core::json_quote_space_controls(text);
}

void counts(std::ostream& output, const char* name, const std::map<std::string, std::uint64_t>& values,
            const char* separator = ", ") {
    output << separator << "\"" << name << "\": {";
    bool first = true;
    for (const auto& [key, count] : values) {
        output << (first ? "" : ", ") << json(key) << ": " << count;
        first = false;
    }
    output << "}";
}
} // namespace

void UnitEmitters::release() {
    drop_prepare_ahead();
    if (released_) return;
    // N1: an unfinished final batch must stop reading the instances before they are released.
    if (final_pending_) {
        final_pending_ = false;
        static_cast<void>(registry_->finish_advance_all());
    }
    // Reports are written after teardown. Preserve the last live state before releasing handles.
    emitting_at_release_ = emitting_units();
    released_ = true;
    backend_->set_emitter_reuse(false);
    for (Ship& ship : ships_) {
        for (const Running& running : ship.running) static_cast<void>(registry_->release(running.handle));
        ship.running.clear();
        orphan_clone(ship);
    }
    for (CloneProxy& proxy : clone_orphans_) {
        if (proxy.life) static_cast<void>(proxy.life->release_all());
    }
    clone_orphans_.clear();
    for (const Running& trail : trails_) static_cast<void>(registry_->release(trail.handle));
    trails_live_at_release_ = trails_.size();
    trails_.clear();
    backend_->release_prewarm();
}

UnitEmitters::Emitting UnitEmitters::emitting_units() const {
    Emitting emitting;
    for (const Ship& ship : ships_) {
        for (const Running& effect : ship.running) {
            if (effect.draining) continue;
            const auto wanted = std::find_if(ship.wanted.begin(), ship.wanted.end(),
                [&](const Wanted& entry) { return entry.proxy == effect.proxy; });
            if (wanted != ship.wanted.end()) ++emitting[ship.entity][wanted->proxy_name];
        }
    }
    return emitting;
}

void UnitEmitters::write_report(std::ostream& output) const {
    std::uint64_t running = 0;
    for (const Ship& ship : ships_) running += ship.running.size();
    output << "  \"unit_emitters\": {\"frames\": " << frames_count_ << ", \"samples\": " << samples_
           << ", \"ships\": " << ships_.size() << ", \"plans\": " << plans_ << ", \"running\": " << running
           << ", \"max_running\": " << max_running_ << ", \"max_particles\": " << max_particles_;
    output << ", \"asset_prepare\": {\"model_requests\": " << prepared_model_requests_
           << ", \"models\": " << prepared_models_ << ", \"effect_path_requests\": " << prepared_system_requests_
           << ", \"systems\": " << prepared_systems_ << ", \"source_bytes\": " << prepared_source_bytes_
           << ", \"cpu_ms\": " << asset_prepare_ms_;
    counts(output, "unprepared_model_paths", unprepared_models_);
    counts(output, "late_system_cache_misses", unprepared_systems_);
    counts(output, "late_bind_frame_cache_misses", unprepared_frames_);
    counts(output, "late_mesh_binding_misses", unprepared_bindings_);
    output << '}';
    output << ", \"backend_prewarm\": {\"requested\":" << backend_warm_requested_
           << ",\"admitted\":" << backend_warm_admitted_ << ",\"refused\":" << backend_warm_refused_
           << ",\"refused_program_warmed\":" << backend_warm_refused_programs_
           << ",\"complete\":" << (assets_prepared_ && backend_warm_refused_ == 0 ? "true" : "false")
           << ",\"policies\":" << backend_warm_policies_ << ",\"texture_bytes\":" << backend_warm_texture_bytes_
           << ",\"prepare_ms\":" << backend_warm_ms_ << ",\"fallback\":\"synchronous\""
           << ",\"policy_limit\":" << backend_warm_work_.policy_limit
           << ",\"texture_limit\":" << backend_warm_work_.texture_limit
           << ",\"retained_holders\":" << backend_warm_work_.retained_holders
           << ",\"cache_only_policies\":" << backend_warm_work_.cache_only_policies
           << ",\"demand_references\":" << backend_warm_work_.demand_references
           << ",\"demand_policies\":" << backend_warm_work_.demand_policies
           << ",\"demand_textures\":" << backend_warm_work_.demand_textures
           << ",\"demand_texture_bytes\":" << backend_warm_work_.demand_texture_bytes
           << ",\"demand_complete\":" << (backend_warm_work_.demand_complete ? "true" : "false")
           << ",\"unresolved_policies\":" << backend_warm_work_.unresolved_policies
           << ",\"refusal_references\":{\"policy_limit\":" << backend_warm_work_.refused_policy_limit
           << ",\"texture_limit\":" << backend_warm_work_.refused_texture_limit
           << ",\"missing_texture\":" << backend_warm_work_.refused_missing_texture
           << ",\"backend_create\":" << backend_warm_work_.refused_backend << "}}";
    output << ", \"backend_reuse\": ";
    backend_->write_reuse(output);
    counts(output, "started", started_);
    output << ", \"model_axis\": {";
    bool first_axis = true;
    for (const auto& [name, measured] : model_axis_) {
        if (measured.samples == 0) continue;
        if (!first_axis) output << ", ";
        first_axis = false;
        output << json(name) << ": {\"samples\": " << measured.samples
               << ", \"max_sine_error\": " << measured.max_sine_error
               << ", \"reversed\": " << measured.reversed << "}";
    }
    output << "}";
    counts(output, "deployment_drains_started", deployment_drains_started_);
    output << ", \"invulnerability_drains\": {\"started\": " << invulnerability_drains_started_
           << ", \"finished\": " << invulnerability_drains_finished_ << ", \"cut_short\": "
           << invulnerability_drains_cut_short_ << "}";
    const Emitting units = released_ ? emitting_at_release_ : emitting_units();
    std::map<std::string, std::uint64_t> emitting;
    for (const auto& [unit, proxies] : units) {
        static_cast<void>(unit);
        for (const auto& [proxy, count] : proxies) emitting[proxy] += count;
    }
    counts(output, "emitting", emitting);
    output << ", \"emitting_by_unit\": {";
    bool first_unit = true;
    for (const auto& [unit, proxies] : units) {
        counts(output, std::to_string(unit).c_str(), proxies, first_unit ? "" : ", ");
        first_unit = false;
    }
    output << "}";
    counts(output, "stopped", stopped_);
    counts(output, "not_admitted", not_admitted_);
    counts(output, "start_failed", start_failed_);
    output << ", \"engine_drains\": {\"started\": " << engine_drains_started_ << ", \"finished\": "
           << engine_drains_finished_ << ", \"cut_short\": " << engine_drains_cut_short_ << "}";
    output << ", \"projectile_trails\": {\"started\": " << trails_started_ << ", \"finished\": " << trails_finished_
           << ", \"cut_short\": " << trails_cut_short_ << ", \"live\": " << (released_ ? trails_live_at_release_ : trails_.size())
           << ", \"max_live\": " << max_trails_ << ", \"max_visible_quads\": " << max_trail_quads_ << "}";
    output << ", \"ion_stun_drains\": {\"started\": " << ion_stun_drains_started_ << ", \"finished\": "
           << ion_stun_drains_finished_ << ", \"cut_short\": " << ion_stun_drains_cut_short_ << "}";
    output << ", \"ion_stun_population\": {\"max_particles\": " << ion_stun_max_particles_
           << ", \"dropped_at_capacity\": " << ion_stun_dropped_at_capacity_ << "}";
    output << ", \"power_to_weapons_drains\": {\"started\": " << power_to_weapons_drains_started_
           << ", \"finished\": " << power_to_weapons_drains_finished_ << ", \"cut_short\": "
           << power_to_weapons_drains_cut_short_ << "}";
    // A model projectile's idle clips (its emitters ride their bones): each model and clip, whether it bound, and the poses.
    output << ", \"projectile_idle_clips\": [";
    bool first_clip = true;
    for (const auto& [paths, clip] : projectile_idle_clips_) {
        output << (first_clip ? "" : ", ") << "{\"model\": " << json(paths.first) << ", \"clip\": " << json(paths.second)
               << ", \"bound\": " << (clip ? "true" : "false") << "}";
        first_clip = false;
    }
    output << "], \"projectile_idle_poses\": " << projectile_idle_poses_
           << ", \"projectile_idle_failures\": " << projectile_idle_failures_;
    output << ", \"catchup_screen_space\": {\"frames\": " << ss_.frames << ", \"per_tick\": " << ss_.per_tick
           << ", \"single_pass\": " << ss_.single_pass << ", \"culled\": " << ss_.culled << ", \"unknown\": " << ss_.unknown
           << ", \"idle_visits_skipped\": " << idle_visits_skipped_
           << ", \"error_bins_px\": [";
    for (std::size_t bin = 0; bin < ss_.error_bins.size(); ++bin) output << (bin ? ", " : "") << ss_.error_bins[bin];
    output << "]}";
    output << ", \"folded_frames\": " << folded_frames_ << ", \"caught_up\": " << caught_up_ << ", \"unknown_samples\": " << unknown_samples_
           << ", \"presented_frames\": " << presented_frames_ << ", \"presented_effects\": " << presented_effects_;
    output << ", \"start_log\": [";
    for (std::size_t index = 0; index < start_log_.size(); ++index) {
        const StartRow& row = start_log_[index];
        output << (index ? ", " : "") << "{\"unit\": " << row.entity << ", \"proxy\": " << json(row.proxy)
               << ", \"tick\": " << row.tick << ", \"born\": " << row.born << ", \"origin\": ";
        if (row.origin) {
            output << "[" << (*row.origin)[0] << ", " << (*row.origin)[1] << ", " << (*row.origin)[2] << "]";
        } else {
            output << "null";
        }
        output << ", \"first_age\": " << (row.first_age ? std::to_string(*row.first_age) : std::string("null"))
               << ", \"presented\": " << row.presented
               << ", \"max_visible_quads\": " << row.max_visible_quads << "}";
    }
    output << "], \"start_log_full\": " << (start_log_.size() >= start_log_limit ? "true" : "false");
    output << ", \"engine_brightness\": {";
    bool first = true;
    for (const auto& [entity, brightness] : engine_brightness_) {
        output << (first ? "" : ", ") << "\"" << entity << "\": " << brightness;
        first = false;
    }
    output << "}";
    // #421: the death clones' own proxies.
    std::uint64_t clone_live = 0;
    for (const Ship& ship : ships_) {
        for (const CloneProxy& proxy : ship.clone) {
            if (proxy.life) clone_live += proxy.life->draining().size() + (proxy.life->active() ? 1U : 0U);
        }
    }
    for (const CloneProxy& proxy : clone_orphans_) {
        if (proxy.life) clone_live += proxy.life->draining().size() + (proxy.life->active() ? 1U : 0U);
    }
    output << ", \"death_clones\": {\"ships\": " << clone_ships_ << ", \"live\": " << clone_live
           << ", \"max_live\": " << clone_max_live_ << ", \"orphans\": " << clone_orphans_.size()
           << ", \"max_particles\": " << clone_max_particles_
           << ", \"dropped_at_capacity\": " << clone_dropped_at_capacity_
           << ", \"drains_released\": " << clone_drains_released_
           << ", \"drains_cut_short\": " << clone_drains_cut_short_ << ", \"drains_reset\": " << clone_drains_reset_
           << ", \"reappearance\": " << json(particles::to_string(clone_reappearance));
    counts(output, "started", clone_started_);
    counts(output, "hidden", clone_hidden_);
    counts(output, "not_run", clone_not_run_);
    counts(output, "failed", clone_failed_);
    output << ", \"start_log\": [";
    for (std::size_t index = 0; index < clone_log_.size(); ++index) {
        const CloneStartRow& row = clone_log_[index];
        output << (index ? ", " : "") << "{\"unit\": " << row.entity << ", \"proxy\": " << json(row.proxy)
               << ", \"tick\": " << row.tick << ", \"born\": " << row.born << "}";
    }
    output << "], \"start_log_full\": " << (clone_log_.size() >= start_log_limit ? "true" : "false") << "}";
    output << ", \"failure\": " << (failure_.empty() ? std::string("null") : json(failure_)) << "},\n";
}

} // namespace eawr::presentation::godot_backend
