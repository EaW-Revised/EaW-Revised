#include "eawr/core/json_text.hpp"
#include "eawr/core/load_profile.hpp"
#include "battle_effects.hpp"

#include "eawr/presentation/space/space.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/start.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

#include "battle_effects_internal.hpp"

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace tactical = sim::tactical;
using namespace battle_effects_detail;

namespace {

[[nodiscard]] std::string json(const std::string_view text) {
    return eawr::core::json_quote_space_controls(text);
}
} // namespace

void BattleEffects::release() {
    if (released_) return;
    // The capture report is written after resources are released; retain its last shown count.
    move_feedback_at_release_ = static_cast<std::uint64_t>(std::count_if(effects_.begin(), effects_.end(), [this](const auto& effect) {
        return std::find(move_particles_.begin(), move_particles_.end(), effect.particle) != move_particles_.end();
    }));
    released_ = true;
    backend_->set_emitter_reuse(false);
    for (auto& [name, look] : healing_lightning_) {
        static_cast<void>(name);
        if (look.batch.resource != 0) backend_->destroy_emitter(look.batch.resource);
        look.batch.resource = 0;
    }
    for (const LiveEffect& effect : effects_) static_cast<void>(registry_->release(effect.handle));
    effects_.clear();
    registry_->evict_idle();
    energy_owner_effects_.clear();
    leech_effects_.clear();
    laser_particle_ticks_.clear();
    status_effects_.clear();
    spawned_projectile_types_.clear();
    noted_pair_.reset();
    for (auto& look : hero_beams_) {
        if (look.lightning.batch.resource != 0) backend_->destroy_emitter(look.lightning.batch.resource);
        look.lightning.batch.resource = 0;
        look.lightning.active_at_release = look.lightning.sources.size(); look.lightning.sources.clear();
        if (look.batch.resource != 0) backend_->destroy_emitter(look.batch.resource);
        look.batch.resource = 0;
        if (look.sparks.resource != 0) backend_->destroy_emitter(look.sparks.resource);
        look.sparks.resource = 0;
        look.active_at_release = look.births.size();
        look.births.clear();
    }
    for (auto& [name, look] : land_beams_) {
        static_cast<void>(name);
        if (look.batch.resource != 0) backend_->destroy_emitter(look.batch.resource);
        look.batch.resource = 0;
        look.active_at_release = look.sources.size(); look.sources.clear();
    }
    for (auto& entry : defence_batches_) {
        if (entry.second.resource != 0) backend_->destroy_emitter(entry.second.resource);
        entry.second.resource = 0;
    }
    for (auto& entry : effect_mesh_batches_) {
        if (entry.second.resource != 0) backend_->destroy_emitter(entry.second.resource);
        entry.second.resource = 0;
    }
    model_effects_.clear();
    for (auto& [type, look] : leech_beams_) {
        static_cast<void>(type);
        if (look.lightning.batch.resource != 0) backend_->destroy_emitter(look.lightning.batch.resource);
        look.lightning.batch.resource = 0;
        look.lightning.active_at_release = look.lightning.sources.size(); look.lightning.sources.clear();
        if (look.batch.resource != 0) backend_->destroy_emitter(look.batch.resource);
        if (look.sparks.resource != 0) backend_->destroy_emitter(look.sparks.resource);
        look.batch.resource = 0; look.sparks.resource = 0;
        look.active_at_release = look.births.size(); look.births.clear();
    }
    defence_zaps_.clear();
    for (Batch* target : {&kites_, &beams_}) {
        if (target->resource != 0) backend_->destroy_emitter(target->resource);
        target->resource = 0;
    }
    backend_->release_prewarm();
}

void BattleEffects::write_report(std::ostream& output) const {
    output << "  \"battle_effects\": {\"frames\": " << frames_ << ", \"projectiles_drawn\": " << projectiles_drawn_
           << ", \"projectiles_hidden\": " << projectiles_hidden_ << ", \"late_shots\": {\"placed\": " << late_placed_
           << ", \"out_of_view\": " << late_out_of_view_ << "}" << ", \"max_kites\": " << max_kites_
           << ", \"kites_head_leading\": " << kites_head_leading_ << ", \"kites_head_trailing\": " << kites_head_trailing_
           << ", \"kite_axis\": {\"samples\": " << kite_axis_samples_ << ", \"max_sine_error\": "
           << kite_axis_max_sine_ << ", \"reversed\": " << kite_axis_reversed_ << "}"
           << ", \"max_beams\": " << max_beams_ << ", \"projectile_models_drawn\": " << models_drawn_ << ", \"live_effects\": " << effects_.size()
           << ", \"max_live_effects\": " << max_live_effects_ << ", \"effects_dropped\": " << effects_dropped_
           << ", \"backend_reuse\": ";
    backend_->write_reuse(output);
    const auto warm = backend_->program_prewarm_work();
    output << ", \"prewarm\": {\"programs\":" << warm.programs
           << ",\"program_limit\":" << GodotParticleBackend::prewarm_program_limit()
           << ",\"references\":" << warm.references << ",\"skipped_references\":" << warm.skipped_references
           << ",\"requested\":" << warm.requested << ",\"duplicate_requests\":" << warm.duplicate_requests
           << ",\"refused\":" << warm.refused << ",\"decoded_systems\":" << warm.decoded_systems
           << ",\"prepare_ms\":" << warm.prepare_ms << ",\"lookup_ms\":" << warm.lookup_ms
           << ",\"prepared_shaders\":" << warm.prepared_shaders << ",\"live_shaders\":" << warm.live_shaders
           << ",\"backend_live_rids\":" << backend_->live_rids() << "}";
    output << ", \"healing_pulses\": " << healing_pulses_ << ", \"healing_particles\": " << healing_particles_
           << ", \"healing_bolt_samples\": " << healing_bolt_samples_ << ", \"healing_bolts_peak\": " << healing_bolts_peak_;
    output << ", \"laser_z_scales\": [" << laser_scales_.beam << ',' << laser_scales_.kite << ']'
           << ", \"max_beam_width\": " << max_beam_width_ << ", \"max_kite_width\": " << max_kite_width_;
    output << ", \"laser_depth\": {\"clips\": [" << effect_clips_[0] << ',' << effect_clips_[1] << ']';
    const auto depth_sample = [&](const char* name, const auto& sample) {
        output << ", \"" << name << "\": ";
        if (sample) output << "{\"view_depth\":" << (*sample)[0] << ",\"normalized_depth\":" << (*sample)[1]
            << ",\"factor\":" << (*sample)[2] << ",\"half_width\":" << (*sample)[3] << '}';
        else output << "null";
    };
    depth_sample("first_kite", first_kite_depth_);
    depth_sample("first_beam", first_beam_depth_);
    output << '}';
    output << ", \"shield_leech_beams_drawn\": " << leech_beams_drawn_;
    output << ", \"laser_beam_tiles\": " << laser_beam_tiles_ << ", \"laser_particles\": " << laser_particles_;
    output << ", \"laser_continuation_beams\": " << laser_continuation_beams_
           << ", \"laser_continuation_ticks\": " << laser_continuation_ticks_.size()
           << ", \"laser_beams_before_fire\": " << laser_beams_before_fire_;
    output << ", \"energy_beams_drawn\": " << energy_beams_drawn_ << ", \"tractor_beams_drawn\": " << tractor_beams_drawn_
           << ", \"defence_beams_drawn\": " << defence_beams_drawn_;
    // TBF-01/05: preserve float mesh coordinates when a contract measures the
    // reported width or socket position far from the world origin.
    const auto beam_precision = output.precision(std::numeric_limits<float>::max_digits10);
    const auto lightning_report = [&](const auto& lightning) {
        output << ",\"lightning\":{\"name\":" << json(lightning.name) << ",\"texture\":" << json(lightning.texture)
            << ",\"bolts_created\":" << lightning.bolts_created << ",\"segments_drawn\":" << lightning.segments_drawn
            << ",\"active_sources\":" << (released_ ? lightning.active_at_release : lightning.sources.size())
            << ",\"last_start\":[" << lightning.last_start[0] << ',' << lightning.last_start[1] << ',' << lightning.last_start[2]
            << "],\"last_end\":[" << lightning.last_end[0] << ',' << lightning.last_end[1] << ',' << lightning.last_end[2]
            << "],\"last_uv_ends\":[" << lightning.last_uv_ends[0] << ',' << lightning.last_uv_ends[1] << ','
            << lightning.last_uv_ends[2] << ',' << lightning.last_uv_ends[3] << ',' << lightning.last_uv_ends[4] << ','
            << lightning.last_uv_ends[5] << "]}";
    };
    output << ", \"model_effects\": {\"started\": " << model_effects_started_ << ", \"frames_drawn\": " << model_effect_frames_
        << ", \"triangles\": " << model_effect_triangles_ << ", \"largest_radius\": " << model_effect_radius_ << ", \"first_light\": [";
    if (const auto& light = model_effect_first_light_) output << (*light)[0] << ", " << (*light)[1] << ", " << (*light)[2];
    output << "]}";
    output << ", \"land_beams_drawn\": " << land_beams_drawn_ << ", \"land_beams_on_clones\": " << land_beams_on_clones_ << ", \"land_beam_looks\": [";
    for (bool first = true; const auto& [name, look] : land_beams_) {
        output << (first ? "{\"effect\":" : ",{\"effect\":") << json(name);
        lightning_report(look); output << '}';
        first = false;
    }
    output << ']';
    output << ", \"hero_beam_looks\": [";
    for (std::size_t index = 0; index < hero_beams_.size(); ++index) {
        const auto& look = hero_beams_[index];
        output << (index ? "," : "") << "{\"width\":" << look.width << ",\"frames\":" << look.frames
            << ",\"colour\":[" << look.colour.x << ',' << look.colour.y << ',' << look.colour.z << ',' << look.colour.w
            << "],\"sparks_drawn\":" << look.sparks_drawn << ",\"moving_samples\":" << look.moving_samples
            << ",\"last_spark_fraction\":" << look.last_spark_fraction
            << ",\"active_sources\":" << (released_ ? look.active_at_release : look.births.size())
            << ",\"origin_from_pose\":" << (look.last_origin_from_pose ? "true" : "false")
            << ",\"source_position\":[" << look.last_source.position[0] << ',' << look.last_source.position[1] << ',' << look.last_source.position[2]
            << "],\"source_yaw\":" << look.last_source.yaw_degrees << ",\"source_roll\":" << look.last_source.roll_degrees
            << ",\"bind_origin\":[" << look.last_bind_origin[0] << ',' << look.last_bind_origin[1] << ',' << look.last_bind_origin[2] << ']'
            << ",\"last_quad\":[";
        for (std::size_t vertex = 0; vertex < look.last_quad.size(); ++vertex) {
            const auto& point = look.last_quad[vertex];
            output << (vertex ? "," : "") << "[" << point.position.x << ',' << point.position.y << ',' << point.position.z
                << ',' << point.u << ',' << point.v << ']';
        }
        output << ']'; lightning_report(look.lightning); output << '}';
    }
    output << ']';
    output << ", \"leech_beam_looks\": [";
    bool first_leech = true;
    for (const auto& [type, look] : leech_beams_) {
        output << (first_leech ? "" : ",") << "{\"type\":" << type
            << ",\"origin_from_pose\":" << (look.last_origin_from_pose ? "true" : "false")
            << ",\"source_position\":[" << look.last_source.position[0] << ',' << look.last_source.position[1] << ',' << look.last_source.position[2]
            << "],\"source_yaw\":" << look.last_source.yaw_degrees << ",\"source_roll\":" << look.last_source.roll_degrees
            << ",\"bind_origin\":[" << look.last_bind_origin[0] << ',' << look.last_bind_origin[1] << ',' << look.last_bind_origin[2]
            << "],\"last_quad\":[";
        for (std::size_t vertex = 0; vertex < look.last_quad.size(); ++vertex) {
            const auto& point = look.last_quad[vertex].position;
            output << (vertex ? "," : "") << '[' << point.x << ',' << point.y << ',' << point.z << ']';
        }
        output << ']'; lightning_report(look.lightning); output << '}';
        first_leech = false;
    }
    output << ']';
    output.precision(beam_precision);
    const auto move_active = released_ ? move_feedback_at_release_
        : static_cast<std::uint64_t>(std::count_if(effects_.begin(), effects_.end(), [this](const auto& effect) {
        return std::find(move_particles_.begin(), move_particles_.end(), effect.particle) != move_particles_.end();
    }));
    output << ", \"move_feedback_active\": " << move_active << ", \"move_feedback_scale\": " << move_scale_;
    const auto counts = [&output](const char* name, const std::map<std::string, std::uint64_t>& values) {
        output << ", \"" << name << "\": {";
        bool first = true;
        for (const auto& [key, count] : values) {
            if (count == 0) continue;
            output << (first ? "" : ", ") << json(key) << ": " << count;
            first = false;
        }
        output << "}";
    };
    counts("spawned", spawned_);
    counts("detail_suppressed", detail_suppressed_);
    counts("spawn_failed", spawn_failed_);
    counts("expired", expired_);
    const auto point = [&output](const particles::Vec3 value) {
        output << '[' << value.x << ',' << value.y << ',' << value.z << ']';
    };
    output << ", \"contacts\": {\"attached\": " << contact_attached_ << ", \"missing\": " << contact_missing_
           << ", \"hidden\": " << contact_hidden_ << ", \"removed\": " << contact_removed_ << ", \"samples\": [";
    for (std::size_t index = 0; index < contact_samples_.size(); ++index) {
        const auto& sample = contact_samples_[index];
        output << (index ? "," : "") << "{\"sample\":" << sample.sample << ",\"handle\":" << sample.handle
               << ",\"key\":" << json(sample.key) << ",\"age\":" << sample.age << ",\"attached\":"
               << (sample.contact ? "true" : "false") << ",\"owner\":" << (sample.contact ? sample.contact->owner : 0)
               << ",\"bone\":" << (sample.contact ? sample.contact->bone : 0) << ",\"origin\":";
        point(sample.frame.origin);
        output << ",\"bounds\":" << (sample.bounds ? "true" : "false") << ",\"centre\":";
        point(sample.centre);
        output << ",\"detached\":" << (sample.detached ? "true" : "false") << '}';
    }
    output << "]}";
    output << ", \"effect_admission\": ";
    registry_->write_admission_report(output);
    output << ", \"effect_eligible_requests\":" << eligible_effects_ << ",\"effect_refusals\":[";
    for (std::size_t index = 0; index < refused_effects_.size(); ++index) {
        const auto& refused = refused_effects_[index];
        output << (index ? "," : "") << "{\"tick\":" << refused.tick << ",\"birth\":" << refused.birth
            << ",\"lifetime\":" << refused.lifetime << ",\"key\":" << json(refused.key)
            << ",\"requested_bytes\":" << refused.requested_bytes << ",\"admitted_bytes\":" << refused.admitted_bytes
            << ",\"reason\":" << json(particles::EffectRegistry::refusal_name(refused.reason)) << '}';
    }
    output << "],\"effect_refusal_samples_full\":" << (refused_effects_.size() >= spawn_log_limit ? "true" : "false");
    counts("projectiles_not_drawn", not_drawn_);
    counts("projectile_terminal_culls", terminal_culls_);
    // #862 (AB-66): ability shots fired and their drawn frames, by the projectile type they drew as.
    counts("ability_shots_fired", ability_shots_fired_);
    counts("ability_shot_frames_drawn", ability_shots_drawn_);
    counts("reflected_shot_frames_drawn", reflected_shots_drawn_);
    // #456 BP-62: each model projectile pool: its slots, the most bound at once, the flights it
    // took and those it refused (every slot bound or resting).
    output << ", \"projectile_models\": {";
    for (auto pool = model_pools_.begin(); pool != model_pools_.end(); ++pool) {
        output << (pool == model_pools_.begin() ? "" : ", ") << json(pool->first) << ": {\"slots\": "
               << pool->second.slots.size() << ", \"max_bound\": " << pool->second.slots.max_bound()
               << ", \"bindings\": " << pool->second.slots.bindings() << ", \"refused\": "
               << pool->second.slots.refused()
               << ", \"requested\": " << pool->second.slots.requested()
               << ", \"assigned\": " << pool->second.slots.assigned()
               << ", \"peak_requested\": " << pool->second.peak_requested
               << ", \"unique_denied_flights\": " << pool->second.unique_denied_flights
               << ", \"budget_refusals\": " << pool->second.budget_refusals
               << ", \"allocation_failures\": " << pool->second.allocation_failures
               << ", \"recipe_refusals\": " << pool->second.recipe_refusals
               << ", \"growth_attempts\": " << pool->second.slots.growth_attempts()
               << ", \"reserved_proxy_bytes\": " << pool->second.reserved_bytes
               << ", \"budget_probe_available\": " << (pool->second.budget_probe_available ? "true" : "false")
               << ", \"last_refusal_bytes\": " << pool->second.last_refusal_bytes
               << ", \"last_refusal\": " << json(pool->second.last_refusal) << ", \"plain_surfaces\": ";
        if (const auto& plain = pool->second.plain) output << "{\"reach\": " << plain->reach << ", \"bare\": " << (plain->bare ? "true" : "false") << "}}";
        else output << "null}";
    }
    output << "}, \"hit_picks\": {\"by_projectile\": " << hit_picks_by_projectile_ << ", \"by_event\": "
           << hit_picks_by_event_ << "}";
    output << ", \"shield_hits\": {\"on_mesh\": " << shield_on_mesh_ << ", \"no_mesh\": " << shield_no_mesh_
           << ", \"mesh_missed\": " << shield_mesh_missed_ << ", \"in_step\": " << shield_in_step_
           << ", \"ahead\": " << shield_ahead_ << ", \"casts\": {\"casts\": " << shield_casts_.casts
           << ", \"sphere_rejects\": " << shield_casts_.sphere_rejects << ", \"chunks_tested\": "
           << shield_casts_.chunks_tested << ", \"triangles_tested\": " << shield_casts_.triangles_tested
           << ", \"max_triangles_per_cast\": " << shield_casts_.max_triangles_per_cast << "}, \"meshes\": {";
    for (auto mesh = shield_meshes_.begin(); mesh != shield_meshes_.end(); ++mesh) {
        output << (mesh == shield_meshes_.begin() ? "" : ", ") << json(mesh->first) << ": {\"shield\": "
               << (mesh->second.first ? "true" : "false") << ", \"triangles\": " << mesh->second.second << "}";
    }
    const auto triple = [](const std::array<double, 3>& value) {
        char text[96];
        std::snprintf(text, sizeof(text), "[%.3f, %.3f, %.3f]", value[0], value[1], value[2]);
        return std::string(text);
    };
    output << "}, \"samples\": [";
    for (std::size_t index = 0; index < shield_samples_.size(); ++index) {
        const ShieldSample& sample = shield_samples_[index];
        output << (index ? ", " : "") << "{\"tick\": " << sample.tick << ", \"target\": " << sample.target
               << ", \"contact\": " << triple(sample.contact) << ", \"placed\": " << triple(sample.placed)
               << ", \"direction\": " << triple(sample.direction) << "}";
    }
    output << "]}";
    output << ", \"hit_events\": {";
    for (auto hit = hit_events_.begin(); hit != hit_events_.end(); ++hit) {
        output << (hit == hit_events_.begin() ? "" : ", ") << "\"" << hit->first << "\": " << hit->second;
    }
    output << "}, \"projectile_model_last_tick\": {";
    for (auto row = model_last_posed_tick_.begin(); row != model_last_posed_tick_.end(); ++row) {
        output << (row == model_last_posed_tick_.begin() ? "" : ", ") << "\"" << row->first << "\": " << row->second;
    }
    output << "}, \"spawn_log\": [";
    for (std::size_t index = 0; index < spawn_log_.size(); ++index) {
        const SpawnRow& row = spawn_log_[index];
        output << (index ? ", " : "") << "[" << row.tick << ", " << json(row.key) << ", "
               << (row.first_age ? std::to_string(*row.first_age) : std::string("null")) << "]";
    }
    output << "], \"spawn_log_full\": " << (spawn_log_.size() >= spawn_log_limit ? "true" : "false");
    output << ", \"healing_owner_samples\": [";
    bool first_healing_owner = true;
    for (const SpawnRow& row : spawn_log_) {
        if (!row.key.starts_with("heal_owner:")) continue;
        output << (first_healing_owner ? "" : ", ") << "{\"tick\":" << row.tick << ",\"source\":" << row.owner
               << ",\"particle\":" << json(row.key.substr(11)) << ",\"bone\":" << row.bone
               << ",\"drawn\":" << (row.first_age ? "true" : "false") << '}';
        first_healing_owner = false;
    }
    output << ']';
    output << ", \"healing_target_samples\": [";
    bool first_healing_target = true;
    for (const SpawnRow& row : spawn_log_) {
        if (!row.key.starts_with("heal_target:")) continue;
        output << (first_healing_target ? "" : ", ") << "{\"tick\":" << row.tick << ",\"target\":" << row.owner
               << ",\"particle\":" << json(row.key.substr(12)) << ",\"bone\":" << row.bone
               << ",\"drawn\":" << (row.first_age ? "true" : "false") << '}';
        first_healing_target = false;
    }
    output << ']';
    output << ", \"explosion_frames\": [";
    bool first_explosion = true;
    for (const SpawnRow& row : spawn_log_) {
        if (!row.frame || !(row.key.starts_with("hardpoint:") || row.key.starts_with("death:")
            || row.key.starts_with("self_destruct:") || row.key.starts_with("spin_away:"))) continue;
        const auto explosion_point = [&](const particles::Vec3 value) {
            output << triple({value.x, value.y, value.z});
        };
        output << (first_explosion ? "" : ", ") << "{\"tick\": " << row.tick << ", \"key\": " << json(row.key)
               << ", \"position\": ";
        explosion_point(row.frame->origin);
        output << ", \"basis\": [";
        explosion_point(row.frame->basis.x); output << ", ";
        explosion_point(row.frame->basis.y); output << ", ";
        explosion_point(row.frame->basis.z); output << "]}";
        first_explosion = false;
    }
    output << "]";
    output << ", \"particle_types\": {";
    bool first = true;
    for (const auto& [name, type] : particle_types_) {
        output << (first ? "" : ", ") << json(name) << ": {\"model\": " << json(type.model_path)
               << ", \"lifetime_frames\": " << type.lifetime_frames << ", \"ready\": " << (type.system ? "true" : "false")
               << ", \"cause\": " << json(type.cause) << "}";
        first = false;
    }
    output << "}, \"unresolved\": [";
    for (std::size_t index = 0; index < unresolved_.size(); ++index) {
        output << (index ? ", " : "") << json(unresolved_[index]);
    }
    output << "], \"failure\": " << (failure_.empty() ? std::string("null") : json(failure_)) << "},\n";
}

} // namespace eawr::presentation::godot_backend
