#include "eawr/presentation/diagnostic_switches.hpp"
#include "space_populate.hpp"
#include "eawr/presentation/particles/lane_guard.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/presentation/space/space.hpp"
#include "frame_timer.hpp"
#include "idle_pose_switch.hpp"
#include "perf_trace.hpp"
#include "render_profile_viewport.hpp"
#include "eawr/presentation/render_categories.hpp"
#include <godot_cpp/classes/engine.hpp>

#include "family_textures.hpp"
#include "effect_clock_assets.hpp"
#include "space_populate_internal.hpp"
#include "shield_shell.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/presentation/live/land_attack_clips.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include "eawr/presentation/ui/beacon_placement.hpp"
#include "eawr/presentation/particles/map_attachment_owner.hpp"
#include "eawr/sim/math/geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <tuple>
#include <utility>
#include <variant>

namespace eawr::presentation::godot_backend {
namespace {

// A live unit's model transform from the simulation's position, facing yaw
// and bank roll (#351), and a breakoff prop's pitch (#391). It is the
// placement conversion every placed object goes through
// (scene::placement_transform), which carries FoC's fixed +90 degree model
// turn (#288), so live units and placed objects turn together and the
// simulation's facing needs no compensation.
[[nodiscard]] core::Result<sim::math::Mat3x4> live_unit_transform(const sim::math::Vec3& position,
    const sim::math::Fixed yaw_degrees, const sim::math::Fixed pitch_degrees, const sim::math::Fixed roll_degrees,
    const sim::math::Fixed scale) {
    return scene::placement_transform(position.x, position.y, position.z, yaw_degrees, pitch_degrees, roll_degrees,
                                      scale);
}


} // namespace

void SpacePopulation::pose_pending_units(GodotRenderer& renderer, const particles::StepExecutor* workers) {
    if (!pending_unit_sample_) return;
    const auto sample = *pending_unit_sample_;
    pending_unit_sample_.reset();
    pose_units(renderer, sample, workers);
}

void SpacePopulation::schedule_arrival_sample() noexcept {
    // Preserve an already pending frame (including attract's external clock).
    if (!pending_unit_sample_ && last_unit_sample_) pending_unit_sample_ = last_unit_sample_;
    // Appended idle/turret palettes and additive materials have not seen this sample yet.
    animation_sample_.reset();
    effect_sample_.reset();
}

void SpacePopulation::pose_units(GodotRenderer& renderer, const std::uint32_t sample,
    const particles::StepExecutor* workers) {
    if (render_categories::fighter_experiment()) render_categories::begin_fighter_frame(static_cast<std::uint64_t>(godot::Engine::get_singleton()->get_process_frames()));
    // PF ablation ladder: the skeletons switch keeps the sampling and the bookkeeping and skips the skin uploads.
    const bool skin_uploads_off = diagnostic_switches::active.skeletons;
    last_unit_sample_ = sample;
    idle_frame_ms_ = idle_sample_ms_ = idle_upload_ms_ = 0.0;
    idle_uploaded_ = idle_skipped_ = idle_visited_ = idle_disturbed_ = 0;
    idle_causes_ = {};
    idle_skin_work_ = {};
    FrameTimer frame_timer(trace_frames_ ? &idle_frame_ms_ : nullptr);
    const std::uint32_t held_sample = options_.live_clock ? sample : std::min(sample, options_.animation_frames - 1U);
    if ((!effect_clock_assets_.empty() || !shield_assets_.empty() || renderer.shader_translation_enabled())
        && effect_sample_ != held_sample) {
        effect_sample_ = held_sample;
        const float time = space::environment_effect_time(static_cast<std::uint64_t>(held_sample) + options_.idle_offset);
        // The translated surfaces' TIME is this same clock (legacy #3824): one float per frame, not per surface.
        renderer.set_effect_clock(this, time);
        for (const sim::AssetId asset : effect_clock_assets_) {
            if (auto set = renderer.set_material_scalar(asset, "eawr_effect_time", time); !set) {
                upload_failures_.push_back("additive effect clock: " + core::format_diagnostic(set.error()));
            }
        }
        set_shield_time(renderer, time); // BP-23: the shields of the ships scroll by it too
    }
    if (idle_placements_.empty() || animation_sample_ == held_sample) return;
    animation_sample_ = held_sample;
    idle_posed_sample_ = held_sample;
    // Only the worker path skips unchanged placements; the serial path binds without a placement group and a diagnostic
    // switch uploads nothing, so neither can vouch for one.
    take_idle_disturbance(renderer);
    if (!workers || skin_uploads_off) std::fill(idle_clean_.begin(), idle_clean_.end(), std::uint8_t{0});
    idle_stale_ships_.assign(live_shown_.size(), 0);
    const std::uint64_t tick = static_cast<std::uint64_t>(held_sample) + options_.idle_offset;
    // One participant retains the baseline serial path and allocations.
    if (!workers) {
        std::vector<std::optional<animation::Pose>> poses(idle_placements_.size());
        FrameTimer sample_timer(trace_frames_ ? &idle_sample_ms_ : nullptr);
        for (std::size_t index = 0; index < idle_placements_.size(); ++index) {
            const auto live = idle_live_ships_.find(index);
            if (live != idle_live_ships_.end() && live_retired_[live->second]) continue;
            const bool fighter = render_categories::fighter_experiment() && live != idle_live_ships_.end()
                && diagnostic_fighter(live->second);
            FrameTimer fighter_sample(fighter ? &render_categories::fighter_work.sample_cpu_ms : nullptr, true);
            if (fighter) ++render_categories::fighter_work.idle_samples;
            const IdlePlacement& idle = idle_placements_[index];
            auto pose = animation::sample_idle(*clips_[idle.clip], idle.playback, idle.start_frame, tick,
                                               particles::map_owner_ticks_per_second);
            if (pose) poses[index] = std::move(pose.value());
            else ++idle_sample_failures_;
        }
        sample_timer.finish();
        for (const auto& [idle, ship] : idle_live_ships_) {
            if (poses[idle]) contact_bones_[ship] = poses[idle]->bones;
        }
        if (skin_uploads_off) return;
        FrameTimer upload_timer(trace_frames_ ? &idle_upload_ms_ : nullptr);
        renderer.begin_skin_batch(trace_frames_ && PerfTrace::fine_particle_timings());
        for (const AnimatedInstance& instance : animated_instances_) {
            if (!poses[instance.idle]) continue;
            const auto posed = renderer.set_skin_pose(instance.entity, instance.asset, poses[instance.idle]->bones);
            if (!posed) upload_failures_.push_back("entity " + std::to_string(instance.entity) + " idle pose: "
                                                   + core::format_diagnostic(posed.error()));
        }
        idle_skin_work_ = renderer.end_skin_batch();
        return;
    }
    // A hidden ship's pose is read by nothing: it is made when the ship is listed again (pose_shown_units). A retired
    // ship keeps its row, which drops what it held.
    idle_wanted_.assign(idle_placements_.size(), 1);
    if (idle_on_show_ && !idle_pose::pose_hidden) {
        for (const auto& [idle, ship] : idle_live_ships_) {
            if (ship >= live_shown_.size() || live_shown_[ship] || live_retired_[ship]) continue;
            idle_wanted_[idle] = 0;
            idle_stale_ships_[ship] = 1;
        }
    }
    pose_idle_rows(renderer, held_sample, workers);
}

void SpacePopulation::take_idle_disturbance(GodotRenderer& renderer) {
    // PF idle skin: consume the renderer's disturbance reports (placements one of whose skeletons something else
    // wrote, replaced or freed since the last upload).
    idle_disturbed_groups_.clear();
    renderer.take_idle_skin_disturbance(idle_disturbed_groups_);
    idle_disturbed_ += idle_disturbed_groups_.size();
    const auto causes = renderer.idle_skin_disturbance_reasons();
    for (std::size_t cause = 0; cause < causes.size(); ++cause) idle_causes_[cause] += causes[cause] - idle_causes_seen_[cause];
    idle_causes_seen_ = causes;
    idle_clean_.resize(idle_placements_.size(), 0);
    idle_last_palette_.resize(idle_placements_.size());
    for (const std::uint64_t group : idle_disturbed_groups_)
        if (group != 0 && group <= idle_clean_.size()) idle_clean_[group - 1U] = 0;
}

void SpacePopulation::pose_shown_units(GodotRenderer& renderer, const std::span<const LivePose> poses,
    const particles::StepExecutor* workers) {
    idle_on_show_ = true;
    bool left_behind = false;
    for (const auto& pose : poses) {
        if (pose.ship >= idle_stale_ships_.size() || !idle_stale_ships_[pose.ship] || live_retired_[pose.ship]) continue;
        idle_stale_ships_[pose.ship] = 2;
        left_behind = true;
    }
    if (left_behind) pose_stale_idle(renderer, workers);
}

void SpacePopulation::pose_stale_idle(GodotRenderer& renderer, const particles::StepExecutor* workers) {
    if (!idle_posed_sample_) return;
    FrameTimer frame_timer(trace_frames_ ? &idle_frame_ms_ : nullptr, true);
    take_idle_disturbance(renderer);
    idle_wanted_.assign(idle_placements_.size(), 0);
    for (const auto& [idle, ship] : idle_live_ships_)
        if (ship < idle_stale_ships_.size() && idle_stale_ships_[ship] == 2) idle_wanted_[idle] = 1;
    pose_idle_rows(renderer, *idle_posed_sample_, workers);
    for (auto& ship : idle_stale_ships_) if (ship == 2) ship = 0;
}

void SpacePopulation::ensure_idle_instance_index() {
    const std::size_t placements = idle_placements_.size();
    if (!idle_instance_index_dirty_ && idle_instance_indexed_count_ == animated_instances_.size()
        && idle_instance_offsets_.size() == placements + 1U) {
        return;
    }
    idle_instance_offsets_.assign(placements + 1U, 0U);
    for (const AnimatedInstance& instance : animated_instances_) {
        if (instance.idle < placements) ++idle_instance_offsets_[instance.idle + 1U];
    }
    for (std::size_t i = 0; i < placements; ++i) idle_instance_offsets_[i + 1U] += idle_instance_offsets_[i];
    idle_instance_indices_.resize(idle_instance_offsets_[placements]);
    std::vector<std::uint32_t> cursor(idle_instance_offsets_.begin(), idle_instance_offsets_.begin() + static_cast<std::ptrdiff_t>(placements));
    for (std::uint32_t idx = 0; idx < static_cast<std::uint32_t>(animated_instances_.size()); ++idx) {
        const auto idle = animated_instances_[idx].idle;
        if (idle < placements) idle_instance_indices_[cursor[idle]++] = idx;
    }
    idle_instance_indexed_count_ = animated_instances_.size();
    idle_instance_index_dirty_ = false;
}

void SpacePopulation::pose_idle_rows(GodotRenderer& renderer, const std::uint32_t held_sample,
    const particles::StepExecutor* workers) {
    const bool skin_uploads_off = diagnostic_switches::active.skeletons;
    const std::uint64_t tick = static_cast<std::uint64_t>(held_sample) + options_.idle_offset;
    prepared_idle_.resize(idle_placements_.size());
    auto& prepared = prepared_idle_;
    // Keep each placement's bone storage. A successful sample rewrites every bone, and retired or
    // failed placements must drop the optional before the caller publishes any contacts.
    for (auto& row : prepared) {
        row.palette = {};
        row.work = {};
        row.fighter_sample_ms = row.fighter_palette_ms = 0.0;
        row.failed = row.unchanged = false;
    }
    idle_consumed_.assign(prepared.size(), 0);
    auto& consumed = idle_consumed_;
    if (!skin_uploads_off) {
        ensure_idle_instance_index();
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            if (idle_instance_offsets_[i + 1U] > idle_instance_offsets_[i]) consumed[i] = 1;
        }
    }
    const bool profile = trace_frames_ && PerfTrace::fine_particle_timings();
    FrameTimer sample_timer(trace_frames_ ? &idle_sample_ms_ : nullptr, true);
    const auto prepare = [&](const std::size_t index) {
        if (!idle_wanted_[index]) return;
        auto& row = prepared[index];
        const auto live = idle_live_ships_.find(index);
        if (live != idle_live_ships_.end() && live_retired_[live->second]) {
            row.pose.reset();
            return;
        }
        const bool fighter = render_categories::fighter_experiment() && live != idle_live_ships_.end()
            && live->second < diagnostic_fighters_.size() && diagnostic_fighters_[live->second];
        FrameTimer fighter_sample(fighter ? &row.fighter_sample_ms : nullptr);
        const IdlePlacement& idle = idle_placements_[index];
        if (!row.pose) row.pose.emplace();
        if (!animation::sample_idle(*clips_[idle.clip], idle.playback, idle.start_frame, tick,
                                    particles::map_owner_ticks_per_second, *row.pose)) {
            row.pose.reset();
            row.failed = true;
            return;
        }
        fighter_sample.finish();
        FrameTimer fighter_palette(fighter ? &row.fighter_palette_ms : nullptr);
        if (consumed[index]) {
            row.palette = GodotRenderer::prepare_skin_pose(row.pose->bones, profile ? &row.work : nullptr);
            // Read-only here: the clean flags and last palettes only change on the main thread, outside dispatch.
            row.unchanged = idle_clean_[index] != 0 && GodotRenderer::same_skin_pose(row.palette, idle_last_palette_[index]);
        }
    };
    // Each placement owns its sampled bones and palette; no engine call crosses dispatch.
    if (workers) {
        // A single borrowed reference keeps the executor callback small.
        const auto task = [&prepare](const std::size_t index) { prepare(index); };
        if (!workers->run(prepared.size(), task)) {
            // The executor has joined even on failure. Rebuild every row before publication.
            for (auto& row : prepared) row = PreparedIdle{};
            for (std::size_t index = 0; index < prepared.size(); ++index) prepare(index);
        }
    } else {
        for (std::size_t index = 0; index < prepared.size(); ++index) prepare(index);
    }
    sample_timer.finish();
    // Palettes already own their upload data. Publish in map order, leaving the previous
    // contact buffer as scratch for the next sample. Later code only checks whether sampling succeeded.
    for (const auto& [idle, ship] : idle_live_ships_) {
        if (idle_wanted_[idle] && prepared[idle].pose) contact_bones_[ship].swap(prepared[idle].pose->bones);
    }
    FrameTimer upload_timer(trace_frames_ ? &idle_upload_ms_ : nullptr, true);
    for (const auto& row : prepared) if (row.failed) ++idle_sample_failures_;
    if (skin_uploads_off) return;
    renderer.begin_skin_batch(profile);
    struct BatchGuard {
        GodotRenderer& renderer;
        bool active{true};
        ~BatchGuard() { if (active) static_cast<void>(renderer.end_skin_batch()); }
        SkinPoseWork finish() { active = false; return renderer.end_skin_batch(); }
    } batch_guard{renderer};
    // A clean placement whose palette is byte-equal to its last upload has nothing to write: every instance
    // still holds it (the renderer reports otherwise), so its whole instance range is skipped.
    idle_bind_failed_.assign(prepared.size(), 0);
    idle_uploaded_indices_.clear();
    for (std::uint32_t idle = 0; idle < static_cast<std::uint32_t>(prepared.size()); ++idle) {
        const auto& row = prepared[idle];
        if (idle_wanted_[idle] && row.pose && !row.unchanged
            && idle_instance_offsets_[idle + 1U] > idle_instance_offsets_[idle]) {
            idle_uploaded_indices_.push_back(idle);
        }
    }
    for (const std::uint32_t idle : idle_uploaded_indices_) {
        const std::uint64_t group = static_cast<std::uint64_t>(idle) + 1U;
        const auto begin = idle_instance_offsets_[idle];
        const auto end = idle_instance_offsets_[idle + 1U];
        for (auto pos = begin; pos < end; ++pos) {
            const AnimatedInstance& instance = animated_instances_[idle_instance_indices_[pos]];
            renderer.prepare_shared_idle_surface(group, instance.entity, instance.asset);
        }
    }
    for (const std::uint32_t idle : idle_uploaded_indices_) {
        const std::uint64_t group = static_cast<std::uint64_t>(idle) + 1U;
        const auto& palette = prepared[idle].palette;
        const auto begin = idle_instance_offsets_[idle];
        const auto end = idle_instance_offsets_[idle + 1U];
        for (auto pos = begin; pos < end; ++pos) {
            const AnimatedInstance& instance = animated_instances_[idle_instance_indices_[pos]];
            ++idle_visited_;
            const auto posed = renderer.set_prepared_skin_pose(instance.entity, instance.asset, palette, group);
            if (!posed) {
                idle_bind_failed_[idle] = 1;
                upload_failures_.push_back("entity " + std::to_string(instance.entity) + " idle pose: "
                                           + core::format_diagnostic(posed.error()));
            }
        }
    }
    idle_skin_work_ = batch_guard.finish();
    for (std::size_t index = 0; index < prepared.size(); ++index) {
        if (!idle_wanted_[index]) continue; // what it last uploaded still stands
        const auto& row = prepared[index];
        if (!consumed[index] || !row.pose) {
            idle_clean_[index] = 0;
            idle_last_palette_[index] = {};
        } else if (row.unchanged) {
            ++idle_skipped_;
        } else {
            ++idle_uploaded_;
            idle_clean_[index] = idle_bind_failed_[index] ? 0 : 1;
            idle_last_palette_[index] = idle_bind_failed_[index] ? GodotRenderer::PreparedSkinPose{} : row.palette;
        }
    }
    for (const auto& row : prepared) {
        if (render_categories::fighter_experiment() && row.fighter_sample_ms > 0) {
            ++render_categories::fighter_work.idle_samples;
            render_categories::fighter_work.sample_cpu_ms += row.fighter_sample_ms;
            render_categories::fighter_work.palette_cpu_ms += row.fighter_palette_ms;
        }
        idle_skin_work_.validations += row.work.validations;
        idle_skin_work_.builds += row.work.builds;
        idle_skin_work_.validation_ms += row.work.validation_ms;
        idle_skin_work_.build_ms += row.work.build_ms;
    }
}

bool SpacePopulation::live_ship_drawn(const std::size_t ship) const noexcept {
    return ship < live_decisions_.size() && live_decisions_[ship].has_value();
}

bool SpacePopulation::live_ship_is_death_clone(const std::size_t ship) const noexcept {
    return ship < live_death_clone_.size() && live_death_clone_[ship];
}

bool SpacePopulation::live_ship_emitter_visit(const std::size_t ship) const noexcept {
    if (ship >= live_shown_.size() || ship >= live_death_clone_.size()) return true;
    if (!live_shown_[ship] && !live_death_clone_[ship]) return false;
    return live_ship_drawn(ship) && !live_retired_[ship];
}

bool SpacePopulation::live_damage_effects(const std::size_t ship) const noexcept {
    return ship < live_effect_alternates_.size() && live_alternates_[ship] < 32U
        && (live_effect_alternates_[ship] >> live_alternates_[ship] & 1U) != 0U
        && !options_.placed_ships[ship].construction && live_ship_emitter_visit(ship);
}

std::optional<std::uint32_t> SpacePopulation::live_highest_alternate(const std::size_t ship) const noexcept {
    if (ship >= live_has_alternates_.size() || !live_has_alternates_[ship]) return std::nullopt;
    return live_alternate_counts_[ship];
}

bool SpacePopulation::any_live_damage_effects() const noexcept {
    for (std::size_t ship = 0; ship < live_effect_alternates_.size(); ++ship)
        if (live_damage_effects(ship)) return true;
    return false;
}

bool SpacePopulation::pose_live_turrets(GodotRenderer& renderer, const std::span<const LivePose> poses,
    const std::span<const LiveClipPose> clips, const particles::StepExecutor* workers) {
    if (diagnostic_switches::active.turrets) return true;  // PF ablation ladder: turret animation off
    const bool land = domain() == sim::tactical::BattleDomain::land;
    const auto has_object = [&](const LivePose& request) {
        return request.turret && request.ship < turret_bindings_.size() && turret_bindings_[request.ship];
    };
    // An unbound land object request never seeded the hull. Inline guns must
    // then start from this frame's clip, idle or bind pose.
    const auto object_seeded_hull = [&](const LivePose& request) {
        return land ? has_object(request) : request.turret.has_value();
    };
    // Match land clip admission per surface. A plain mesh on the same model
    // has no skeleton and the renderer rejects a palette for it.
    const auto hull_surface = [land](const GatedInstance& piece) {
        return (!land || piece.skinned) && !piece.gate && !piece.shield && !piece.cloak;
    };
    const auto attached_surface = [land](const GatedInstance& piece, const std::uint32_t slot) {
        return (!land || piece.skinned) && piece.gate && piece.gate->hardpoint == slot
            && piece.gate->art == HardpointGate::Art::attached_model;
    };
    const auto rotation = [](const sim::math::Fixed degrees, const bool pitch) {
        auto matrix = animation::Player::identity_matrix();
        const auto radians = static_cast<float>(degrees.raw()) / static_cast<float>(sim::math::Fixed::scale)
            * 0.017453292519943295F;
        const auto c = std::cos(radians), s = std::sin(radians);
        if (pitch) { matrix[0] = c; matrix[2] = -s; matrix[8] = s; matrix[10] = c; }
        else { matrix[0] = c; matrix[1] = s; matrix[4] = -s; matrix[5] = c; }
        return matrix;
    };
    if (!workers) {
        const auto apply_angles = [&](TurretBinding& binding, const LivePose::TurretPose& angles) {
            const bool barrel = angles.barrel && binding.barrel.has_value();
            if (angles.barrel && !binding.barrel) {
                failure_ = "turret profile requires a missing barrel bone";
                return false;
            }
            auto turret = rotation(angles.yaw, false);
            if (!barrel && !angles.xy_only)
                turret = animation::Player::multiply(turret, rotation(angles.pitch, true));
            if (!binding.player->apply_bone_transform(binding.pose, binding.turret, turret)) return false;
            if (barrel && !angles.xy_only
                && !binding.player->apply_bone_transform(binding.pose, *binding.barrel, rotation(angles.pitch, true))) return false;
            return true;
        };
        for (const auto& request : poses) {
            if (!has_object(request)) continue;
            auto& binding = *turret_bindings_[request.ship];
            if (request.ship >= contact_bones_.size() || contact_bones_[request.ship].size() != binding.pose.bones.size()) {
                failure_ = "ordinary turret pose storage does not match the bound skeleton";
                return false;
            }
            // UA-05: the validated sim profile owns XY-only and usable-barrel admission.
            const bool active_clip = std::any_of(clips.begin(), clips.end(),
                [&](const LiveClipPose& clip) { return clip.ship == request.ship; });
            if (active_clip) {
                // The live clip already sampled this same model skeleton; preserve its local transforms.
                std::copy(contact_bones_[request.ship].begin(), contact_bones_[request.ship].end(), binding.pose.bones.begin());
            } else if (binding.idle) {
                const auto& idle = idle_placements_[*binding.idle];
                auto sampled = animation::sample_idle(*binding.player, idle.playback, idle.start_frame,
                    static_cast<std::uint64_t>(animation_sample_.value_or(0U)) + options_.idle_offset,
                    particles::map_owner_ticks_per_second, binding.pose);
                if (!sampled) { failure_ = core::format_diagnostic(sampled.error()); return false; }
            } else {
                std::copy(binding.bind_bones.begin(), binding.bind_bones.end(), binding.pose.bones.begin());
            }
            if (!apply_angles(binding, *request.turret)) return false;
            // UA-05: storage and bone bindings are prepared once at composition, then reused each frame.
            std::copy(binding.pose.bones.begin(), binding.pose.bones.end(), contact_bones_[request.ship].begin());
            for (auto& bone : binding.pose.bones) {
                if (bone.visible) continue;
                for (animation::Matrix* matrix : {&bone.skin_asset, &bone.model_asset})
                    for (std::size_t index = 0; index < 12; ++index) (*matrix)[index] = 0.0F;
            }
            for (const auto index : piece_index_.pieces(request.ship)) {
                const auto& piece = pieces_[index];
                if (!hull_surface(piece)) continue;
                if (auto posed = renderer.set_skin_pose(piece.instance.entity_id, piece.instance.asset_id, binding.pose.bones); !posed) {
                    failure_ = core::format_diagnostic(posed.error()); return false;
                }
                if (land) binding.applied = request.turret;
            }
        }
        for (const auto& request : poses) {
            if (request.ship >= hardpoint_turret_bindings_.size()) continue;
            auto& bindings = hardpoint_turret_bindings_[request.ship];
            TurretBinding* parent = nullptr;
            for (const auto& turret : request.hardpoint_turrets) {
                const auto found = bindings.find(turret.hardpoint);
                if (found == bindings.end()) continue;
                auto& binding = found->second;
                if (binding.parent_model) {
                    if (!parent) {
                        if (request.ship >= parent_hardpoint_turret_bindings_.size()
                            || !parent_hardpoint_turret_bindings_[request.ship]) continue;
                        parent = &*parent_hardpoint_turret_bindings_[request.ship];
                        const bool active_clip = std::any_of(clips.begin(), clips.end(),
                            [&](const LiveClipPose& clip) { return clip.ship == request.ship; });
                        if (active_clip || object_seeded_hull(request)) {
                            if (contact_bones_[request.ship].size() != parent->pose.bones.size()) return false;
                            std::copy(contact_bones_[request.ship].begin(), contact_bones_[request.ship].end(), parent->pose.bones.begin());
                        } else if (parent->idle) {
                            const auto& idle = idle_placements_[*parent->idle];
                            auto sampled = animation::sample_idle(*clips_[idle.clip], idle.playback, idle.start_frame,
                                static_cast<std::uint64_t>(animation_sample_.value_or(0U)) + options_.idle_offset,
                                particles::map_owner_ticks_per_second, parent->pose);
                            if (!sampled) { failure_ = core::format_diagnostic(sampled.error()); return false; }
                        } else {
                            std::copy(parent->bind_bones.begin(), parent->bind_bones.end(), parent->pose.bones.begin());
                        }
                    }
                    parent->turret = binding.turret;
                    parent->barrel = binding.barrel;
                    if (!apply_angles(*parent, turret.angles)) return false;
                    binding.applied = turret.angles;
                    continue;
                }
                std::copy(binding.bind_bones.begin(), binding.bind_bones.end(), binding.pose.bones.begin());
                if (!apply_angles(binding, turret.angles)) return false;
                for (auto& bone : binding.pose.bones) {
                    if (bone.visible) continue;
                    for (animation::Matrix* matrix : {&bone.skin_asset, &bone.model_asset})
                        for (std::size_t index = 0; index < 12; ++index) (*matrix)[index] = 0.0F;
                }
                for (const auto index : piece_index_.pieces(request.ship)) {
                    const auto& piece = pieces_[index];
                    if (!attached_surface(piece, turret.hardpoint)) continue;
                    if (auto posed = renderer.set_skin_pose(piece.instance.entity_id, piece.instance.asset_id, binding.pose.bones); !posed) {
                        failure_ = core::format_diagnostic(posed.error());
                        return false;
                    }
                    binding.applied = turret.angles;
                }
            }
            if (parent) {
                // HPT-07: compose all inline HP rotations, then publish/upload one palette per hull.
                std::copy(parent->pose.bones.begin(), parent->pose.bones.end(), contact_bones_[request.ship].begin());
                for (auto& bone : parent->pose.bones) {
                    if (bone.visible) continue;
                    for (animation::Matrix* matrix : {&bone.skin_asset, &bone.model_asset})
                        for (std::size_t index = 0; index < 12; ++index) (*matrix)[index] = 0.0F;
                }
                for (const auto index : piece_index_.pieces(request.ship)) {
                    const auto& piece = pieces_[index];
                    if (!hull_surface(piece)) continue;
                    if (auto posed = renderer.set_skin_pose(piece.instance.entity_id, piece.instance.asset_id, parent->pose.bones); !posed) {
                        failure_ = core::format_diagnostic(posed.error()); return false;
                    }
                }
            }
        }
        return true;
    }
    // Keep duplicate detection over the whole roster, including ships with no turret work.
    // The two phases share compact rows but still publish in their original request order.
    turret_ships_.assign(std::max(turret_bindings_.size(), hardpoint_turret_bindings_.size()), 0);
    bool disjoint = true;
    ordinary_turret_rows_.clear();
    hardpoint_turret_rows_.clear();
    auto& piece_rows = turret_piece_rows_;
    piece_rows.clear();
    // PopulationIndex queries update diagnostic counters. Borrow each active ship's pieces
    // on the caller and drop the spans on every exit after the joined jobs.
    struct ClearPieceRows {
        std::vector<TurretRow>& rows;
        ~ClearPieceRows() { rows.clear(); }
    } clear_piece_rows{piece_rows};
    for (std::size_t index = 0; index < poses.size(); ++index) {
        const auto& request = poses[index];
        const std::size_t ship = request.ship;
        if (ship >= turret_ships_.size()) continue;
        if (turret_ships_[ship]) disjoint = false;
        turret_ships_[ship] = 1;
        const bool has_turret = has_object(request);
        const bool has_hardpoints = !request.hardpoint_turrets.empty() && ship < hardpoint_turret_bindings_.size()
            && !hardpoint_turret_bindings_[ship].empty();
        if (!has_turret && !has_hardpoints) continue;
        if (has_turret) ordinary_turret_rows_.push_back(piece_rows.size());
        if (has_hardpoints) hardpoint_turret_rows_.push_back(piece_rows.size());
        piece_rows.push_back({index, piece_index_.pieces(ship)});
    }
    // Retain warmed row capacity and discard any staging left by an interrupted phase.
    auto& staged = turret_staged_;
    if (staged.size() < piece_rows.size()) staged.resize(piece_rows.size());
    for (auto& row : staged) row.clear();
    auto& errors = turret_errors_;
    errors.resize(piece_rows.size());
    for (auto& error : errors) error.clear();
    auto& succeeded = turret_succeeded_;
    succeeded.resize(piece_rows.size());
    const auto stage = [&](const std::size_t index, const sim::RenderInstance& instance,
        const GodotRenderer::PreparedSkinPose& palette) {
        if (!palette) { errors[index] = "skin pose contains a non-finite palette matrix"; return false; }
        staged[index].push_back({instance.entity_id, instance.asset_id, palette});
        return true;
    };
    using BoneEdits = animation::detail::BoneTransformBatch;
    const auto apply_angles = [&](const TurretBinding& binding, const LivePose::TurretPose& angles,
                                  BoneEdits& edits, std::string& error) {
        const bool barrel = angles.barrel && binding.barrel.has_value();
        if (angles.barrel && !binding.barrel) {
            error = "turret profile requires a missing barrel bone";
            return false;
        }
        auto turret = rotation(angles.yaw, false);
        if (!barrel && !angles.xy_only)
            turret = animation::Player::multiply(turret, rotation(angles.pitch, true));
        if (!edits.apply(binding.turret, turret)) return false;
        if (barrel && !angles.xy_only && !edits.apply(*binding.barrel, rotation(angles.pitch, true))) return false;
        return true;
    };
    const auto ordinary = [&](const std::size_t index) {
        const auto& request = poses[piece_rows[index].pose];
        auto& binding = *turret_bindings_[request.ship];
        if (request.ship >= contact_bones_.size() || contact_bones_[request.ship].size() != binding.pose.bones.size()) {
            errors[index] = "ordinary turret pose storage does not match the bound skeleton";
            return false;
        }
        // UA-05: the validated sim profile owns XY-only and usable-barrel admission.
        const bool active_clip = std::any_of(clips.begin(), clips.end(),
            [&](const LiveClipPose& clip) { return clip.ship == request.ship; });
        if (active_clip) {
            // The live clip already sampled this same model skeleton; preserve its local transforms.
            std::copy(contact_bones_[request.ship].begin(), contact_bones_[request.ship].end(), binding.pose.bones.begin());
        } else if (binding.idle) {
            const auto& idle = idle_placements_[*binding.idle];
            auto sampled = animation::sample_idle(*binding.player, idle.playback, idle.start_frame,
                static_cast<std::uint64_t>(animation_sample_.value_or(0U)) + options_.idle_offset,
                particles::map_owner_ticks_per_second, binding.pose);
            if (!sampled) { errors[index] = core::format_diagnostic(sampled.error()); return false; }
        } else {
            std::copy(binding.bind_bones.begin(), binding.bind_bones.end(), binding.pose.bones.begin());
        }
        {
            BoneEdits edits(*binding.player, binding.pose);
            if (!apply_angles(binding, *request.turret, edits, errors[index])) return false;
        }
        // UA-05: storage and bone bindings are prepared once at composition, then reused each frame.
        std::copy(binding.pose.bones.begin(), binding.pose.bones.end(), contact_bones_[request.ship].begin());
        for (auto& bone : binding.pose.bones) {
            if (bone.visible) continue;
            for (animation::Matrix* matrix : {&bone.skin_asset, &bone.model_asset})
                for (std::size_t entry = 0; entry < 12; ++entry) (*matrix)[entry] = 0.0F;
        }
        GodotRenderer::PreparedSkinPose palette;
        for (const auto piece_index : piece_rows[index].pieces) {
            const auto& piece = pieces_[piece_index];
            if (!hull_surface(piece)) continue;
            if (!palette) palette = GodotRenderer::prepare_skin_pose(binding.pose.bones);
            if (auto posed = stage(index, piece.instance, palette); !posed) {
                return false;
            }
        }
        return true;
    };
    const auto hardpoints = [&](const std::size_t index) {
        const auto& request = poses[piece_rows[index].pose];
        auto& bindings = hardpoint_turret_bindings_[request.ship];
        TurretBinding* parent = nullptr;
        // Inline hardpoints share the hull pose. Attached models have independent
        // poses and can stage their palettes without inspecting the pending hull.
        std::optional<BoneEdits> parent_edits;
        for (const auto& turret : request.hardpoint_turrets) {
            const auto found = bindings.find(turret.hardpoint);
            if (found == bindings.end()) continue;
            auto& binding = found->second;
            if (binding.parent_model) {
                if (!parent) {
                    if (request.ship >= parent_hardpoint_turret_bindings_.size()
                        || !parent_hardpoint_turret_bindings_[request.ship]) continue;
                    parent = &*parent_hardpoint_turret_bindings_[request.ship];
                    const bool active_clip = std::any_of(clips.begin(), clips.end(),
                        [&](const LiveClipPose& clip) { return clip.ship == request.ship; });
                    if (active_clip || object_seeded_hull(request)) {
                        if (contact_bones_[request.ship].size() != parent->pose.bones.size()) return false;
                        std::copy(contact_bones_[request.ship].begin(), contact_bones_[request.ship].end(), parent->pose.bones.begin());
                    } else if (parent->idle) {
                        const auto& idle = idle_placements_[*parent->idle];
                        auto sampled = animation::sample_idle(*clips_[idle.clip], idle.playback, idle.start_frame,
                            static_cast<std::uint64_t>(animation_sample_.value_or(0U)) + options_.idle_offset,
                            particles::map_owner_ticks_per_second, parent->pose);
                        if (!sampled) { errors[index] = core::format_diagnostic(sampled.error()); return false; }
                    } else {
                        std::copy(parent->bind_bones.begin(), parent->bind_bones.end(), parent->pose.bones.begin());
                    }
                    parent_edits.emplace(*parent->player, parent->pose);
                }
                parent->turret = binding.turret;
                parent->barrel = binding.barrel;
                if (!apply_angles(*parent, turret.angles, *parent_edits, errors[index])) return false;
                binding.applied = turret.angles;
                continue;
            }
            std::copy(binding.bind_bones.begin(), binding.bind_bones.end(), binding.pose.bones.begin());
            {
                BoneEdits edits(*binding.player, binding.pose);
                if (!apply_angles(binding, turret.angles, edits, errors[index])) return false;
            }
            for (auto& bone : binding.pose.bones) {
                if (bone.visible) continue;
                for (animation::Matrix* matrix : {&bone.skin_asset, &bone.model_asset})
                    for (std::size_t entry = 0; entry < 12; ++entry) (*matrix)[entry] = 0.0F;
            }
            GodotRenderer::PreparedSkinPose palette;
            for (const auto piece_index : piece_rows[index].pieces) {
                const auto& piece = pieces_[piece_index];
                if (!attached_surface(piece, turret.hardpoint)) continue;
                if (!palette) palette = GodotRenderer::prepare_skin_pose(binding.pose.bones);
                if (auto posed = stage(index, piece.instance, palette); !posed) {
                    if (errors[index].empty()) errors[index] = "skin palette preparation failed";
                    return false;
                }
                binding.applied = turret.angles;
            }
        }
        if (parent) {
            // HPT-07: compose all inline HP rotations, then publish/upload one palette per hull.
            parent_edits.reset();
            std::copy(parent->pose.bones.begin(), parent->pose.bones.end(), contact_bones_[request.ship].begin());
            for (auto& bone : parent->pose.bones) {
                if (bone.visible) continue;
                for (animation::Matrix* matrix : {&bone.skin_asset, &bone.model_asset})
                    for (std::size_t entry = 0; entry < 12; ++entry) (*matrix)[entry] = 0.0F;
            }
            GodotRenderer::PreparedSkinPose palette;
            for (const auto piece_index : piece_rows[index].pieces) {
                const auto& piece = pieces_[piece_index];
                if (!hull_surface(piece)) continue;
                if (!palette) palette = GodotRenderer::prepare_skin_pose(parent->pose.bones);
                if (auto posed = stage(index, piece.instance, palette); !posed) {
                    return false;
                }
            }
        }
        return true;
    };
    const auto run_phase = [&](const std::vector<std::size_t>& active, const auto& prepare, const bool object) {
        if (active.empty()) return true;
        const auto task = [&](const std::size_t job) {
            const auto index = active[job];
            succeeded[index] = prepare(index);
        };
        if (disjoint) {
            // StepExecutor joins before task (and its borrowed captures) leaves scope.
            if (!workers->run(active.size(), std::cref(task))) { failure_ = "turret pose workers failed"; return false; }
        } else {
            for (std::size_t job = 0; job < active.size(); ++job) task(job);
        }
        // Only this ordered publication touches renderer state or the engine.
        for (const auto index : active) {
            if (!succeeded[index]) { if (!errors[index].empty()) failure_ = errors[index]; return false; }
            for (const auto& binding : staged[index]) {
                if (held_poses_.take(binding.entity, binding.asset, binding.palette)) continue;
                auto posed = renderer.set_prepared_skin_pose(binding.entity, binding.asset, binding.palette);
                if (!posed) { failure_ = core::format_diagnostic(posed.error()); return false; }
            }
            if (land && object && !staged[index].empty()) {
                const auto& request = poses[piece_rows[index].pose];
                turret_bindings_[request.ship]->applied = request.turret;
            }
            staged[index].clear();
        }
        return true;
    };
    return run_phase(ordinary_turret_rows_, ordinary, true) && run_phase(hardpoint_turret_rows_, hardpoints, false);
}

bool SpacePopulation::send_held_poses(GodotRenderer& renderer) {
    return held_poses_.send([&](const sim::EntityId entity, const sim::AssetId asset, const GodotRenderer::PreparedSkinPose& palette) {
        const auto posed = renderer.set_prepared_skin_pose(entity, asset, palette);
        if (!posed) failure_ = "entity " + std::to_string(entity) + " live pose: " + core::format_diagnostic(posed.error());
        return static_cast<bool>(posed);
    });
}

const animation::Player* SpacePopulation::live_clip(const std::size_t ship, const bool alternate) const noexcept {
    if (!alternate && !capture_clips_.empty()) {
        if (const auto capture = capture_clips_.find(ship); capture != capture_clips_.end())
            return capture->second.current.get();
    }
    const auto& bound = alternate ? live_alternate_clips_ : live_clips_;
    return ship < bound.size() && bound[ship] ? clips_[*bound[ship]].get() : nullptr;
}

const std::string* SpacePopulation::land_clip_stem(const std::size_t ship, const std::size_t type) const noexcept {
    const auto clip = land_clip_index(ship, type);
    if (!clip) return nullptr;
    const auto found = land_clip_stems_.find(*clip);
    return found == land_clip_stems_.end() ? nullptr : &found->second;
}

std::optional<animation::ClipPosition> SpacePopulation::capture_point_clip(const std::size_t ship,
    const bool transition, const std::string_view faction, const std::uint32_t pick, const double tick) {
    const auto found = capture_clips_.find(ship);
    if (found == capture_clips_.end()) return std::nullopt;
    CapturePointClips& clips = found->second;
    const auto& bank = transition ? clips.transition : clips.idle;
    const auto mapped = std::find_if(clips.factions.begin(), clips.factions.end(),
        [&](const auto& row) { return core::iequals(row.first, faction); });
    // The debug build draws a random variant for a faction the table does not name; `pick` keeps ours repeatable.
    const std::size_t variant = mapped != clips.factions.end() ? mapped->second
        : bank.empty() ? 0U : pick % bank.size();
    auto next = variant < bank.size() ? bank[variant] : nullptr;
    if (!next && !clips.current)
        for (const auto& clip : clips.idle) if (clip) { next = clip; break; }
    if (next && next != clips.current) { clips.current = std::move(next); clips.since = tick; }
    if (!clips.current || clips.current->playable_frames() == 0) return std::nullopt;
    constexpr std::uint32_t subdivisions = 64;
    const double frame = std::fmod(std::max(0.0, tick - clips.since) * clips.current->frames_per_second()
        / sim::tactical::logical_frames_per_second, static_cast<double>(clips.current->playable_frames()));
    return animation::ClipPosition{static_cast<std::uint64_t>(frame * subdivisions), subdivisions};
}

const animation::Player* SpacePopulation::base_power_clip(const std::size_t ship, const std::size_t type) const noexcept {
    if (base_power_clips_.empty()) return nullptr;
    const auto found = base_power_clips_.find(ship);
    if (found == base_power_clips_.end()) return nullptr;
    if (type == animation::clip_types::shield_on) return found->second.shield_on.get();
    if (type == animation::clip_types::shield_off) return found->second.shield_off.get();
    return (type == animation::clip_types::power_up ? found->second.up : found->second.down).get();
}

std::string SpacePopulation::capture_point_state(const std::size_t ship) const {
    const auto found = capture_clips_.find(ship);
    if (found == capture_clips_.end() || !found->second.current) return {};
    std::string state = std::to_string(found->second.current->playable_frames()) + ':';
    if (ship < contact_bones_.size())
        for (const auto& bone : contact_bones_[ship]) state += bone.visible ? '1' : '0';
    return state;
}

const animation::Player* SpacePopulation::land_clip(const std::size_t ship, const std::size_t type) const noexcept {
    const auto clip = land_clip_index(ship, type);
    return clip ? clips_[*clip].get() : nullptr;
}

std::optional<std::size_t> SpacePopulation::land_clip_index(const std::size_t ship, const std::size_t selector) const noexcept {
    if (ship >= land_clips_.size()) return {};
    const auto& land = land_clips_[ship];
    const auto type = live::clip_variant_type(selector);
    const auto index = live::clip_variant_index(selector);
    if (live::is_duel_clip(selector) || index == 0) {
        const auto row = type + index; // the duel clips follow the clip types
        return row < land.size() ? land[row] : std::nullopt;
    }
    if (type != animation::clip_types::attack || ship >= land_attacks_.size()
        || index > land_attacks_[ship].further.size()) return {};
    return land_attacks_[ship].further[index - 1];
}

std::size_t SpacePopulation::land_attack_clips(const std::size_t ship) const noexcept {
    if (!land_clip_index(ship, animation::clip_types::attack)) return 0;
    return 1U + (ship < land_attacks_.size() ? land_attacks_[ship].further.size() : 0U);
}

bool SpacePopulation::land_attack_layered(const std::size_t ship) const noexcept {
    return ship < land_attacks_.size() && land_attacks_[ship].layered;
}

std::optional<std::size_t> SpacePopulation::land_holster_bone(const std::size_t ship) const noexcept {
    const auto found = land_holster_bones_.find(ship);
    if (found == land_holster_bones_.end()) return std::nullopt;
    return found->second;
}

std::span<const animation::BonePose> SpacePopulation::land_death_source(const sim::EntityId entity,
    const std::size_t ship, const std::size_t type, const std::size_t clone) const noexcept {
    // The last committed sample includes both sides of any interrupted clip blend.
    // A hidden slot can still contain an older occupant's palette.
    if (ship >= live_shown_.size() || !live_shown_[ship] || ship >= contact_bones_.size()
        || ship >= options_.placed_ships.size() || options_.placed_ships[ship].live_entity != entity) return {};
    const auto* source = land_clip(ship, type);
    const auto* destination = live_clip(clone);
    if (!source || !destination || !destination->blend_compatible(*source)
        || source->bone_count() != contact_bones_[ship].size()) return {};
    return contact_bones_[ship];
}

std::optional<animation::ClipPosition> SpacePopulation::land_idle_position(const std::size_t ship,
    const std::uint64_t tick) const noexcept {
    if (ship >= land_idle_.size() || !land_idle_[ship]) return {};
    const auto& idle = *land_idle_[ship];
    const auto* player = land_clip(ship, animation::clip_types::idle);
    if (!player || player->frames_per_second() < 1.0F || std::floor(player->frames_per_second()) != player->frames_per_second()) return {};
    return animation::idle_position(idle.playback, idle.start_frame, player->playable_frames(),
        static_cast<std::uint32_t>(player->frames_per_second()), tick, 30);
}

bool SpacePopulation::live_clip_terminal_hidden(const std::size_t ship) const noexcept {
    const auto held = held_clips_.find(ship);
    return held != held_clips_.end() && held->second.hidden;
}

std::span<const animation::BonePose> SpacePopulation::terminal_clip_bones(const std::size_t ship) const noexcept {
    const auto held = held_clips_.find(ship);
    return held == held_clips_.end() ? std::span<const animation::BonePose>{} : held->second.bones;
}

std::span<const animation::BonePose> SpacePopulation::held_clip_bones(const std::size_t ship,
    const animation::ClipPosition position, const float blend_from) const noexcept {
    const auto held = held_clips_.find(ship);
    if (blend_from != 0.0F || held == held_clips_.end() || held->second.position != position) return {};
    return held->second.bones;
}

void SpacePopulation::prepare_live_clip(const std::size_t index) {
    const auto& request = pending_clip_poses_[index];
    auto& row = prepared_clips_[index];
    if (!row.player || row.cached || request.ship >= live_retired_.size() || live_retired_[request.ship]) return;
    const bool fighter = render_categories::fighter_experiment() && request.ship < diagnostic_fighters_.size()
        && diagnostic_fighters_[request.ship];
    FrameTimer fighter_sample(fighter ? &row.fighter_sample_ms : nullptr);
    if (request.land_type && request.outgoing_land_type && request.land_blend > 0.0F) {
        const auto* outgoing = land_clip(request.ship, *request.outgoing_land_type);
        const bool compatible_position = outgoing && request.position.subdivisions == request.outgoing_position.subdivisions;
        const auto sampled = compatible_position
            ? row.player->sample_blend(request.position.position, *outgoing, request.outgoing_position.position,
                request.position.subdivisions, request.land_blend, row.sample)
            : row.player->sample_position(request.position.position, request.position.subdivisions, row.sample);
        if (!sampled) {
            const auto fallback = row.player->sample_position(request.position.position,
                request.position.subdivisions, row.sample);
            if (!fallback) { row.failure = core::format_diagnostic(fallback.error()); return; }
        }
    } else if (!request.last_stance.empty()) {
        const auto sampled = row.player->sample_transition(request.position.position, request.position.subdivisions,
            request.last_stance, request.blend_from, row.sample);
        if (!sampled) { row.failure = core::format_diagnostic(sampled.error()); return; }
    } else if (request.blend_from > 0.0F) {
        // Keep the existing bind-blend fallback exactly as authored.
        auto pose = animation::sample_death_frame(*row.player, {request.position, request.blend_from});
        if (!pose) { row.failure = core::format_diagnostic(pose.error()); return; }
        row.sample = std::move(pose.value());
    } else {
        const auto sampled = row.player->sample_position(request.position.position,
            request.position.subdivisions, row.sample);
        if (!sampled) { row.failure = core::format_diagnostic(sampled.error()); return; }
    }
    if (request.land_layer) {
        // UA-15: over the finished base pose, blend included. The legs keep their own clip and clock.
        const auto* layer = land_clip(request.ship, *request.land_layer);
        if (layer && layer->blend_compatible(*row.player)) {
            const auto layered = layer->layer_position(request.layer_position.position,
                request.layer_position.subdivisions, row.sample);
            if (!layered) { row.failure = core::format_diagnostic(layered.error()); return; }
        }
    }
    if (request.holster_bone) {
        // WLAN-20: the holster translation on top of the bone's animated local transform; its children follow.
        auto offset = animation::Player::identity_matrix();
        offset[12] = request.holster_offset[0];
        offset[13] = request.holster_offset[1];
        offset[14] = request.holster_offset[2];
        // A pose the offset cannot apply to keeps its animated bone.
        static_cast<void>(row.player->apply_bone_transform(row.sample, *request.holster_bone, offset));
    }
    fighter_sample.finish();
    row.pose = true;
    // A visible unused root does not keep a wreck alive. Check the same
    // attachment or geometry bones that determine each piece's drawn pose.
    row.hidden = row.terminal && !row.geometry.empty();
    for (const auto& [used, attachment] : row.geometry) {
        if (attachment >= 0) {
            const auto bone = static_cast<std::size_t>(attachment);
            if (bone >= row.sample.bones.size() || row.sample.bones[bone].visible) row.hidden = false;
            continue;
        }
        if (used.size() != row.sample.bones.size()
            || std::none_of(used.begin(), used.end(), [](const auto value) { return value != 0; })) {
            row.hidden = false;
            break;
        }
        for (std::size_t bone = 0; bone < used.size(); ++bone)
            if (used[bone] && row.sample.bones[bone].visible) row.hidden = false;
    }
    FrameTimer fighter_palette(fighter ? &row.fighter_palette_ms : nullptr);
    if (row.consumed)
        row.palette = GodotRenderer::prepare_skin_pose(row.sample.bones);
    // BP-47, WLAN-27: an explicitly attached skin follows its connection's
    // visibility. Its weights still use the full transforms, including a
    // hidden hilt's. Collapsing just that influence stretches the blade.
    const auto& bones = row.sample.bones;
    for (const auto clip : row.clips) {
        const auto attachment = live_clip_instances_[clip].skin_attachment;
        if (attachment < 0 || static_cast<std::size_t>(attachment) >= bones.size()) continue;
        const bool visible = bones[static_cast<std::size_t>(attachment)].visible;
        auto& palette = visible ? row.visible_skin : row.hidden_skin;
        if (palette) continue;
        if (visible && !row.hidden_skin && std::all_of(bones.begin(), bones.end(),
                [](const auto& bone) { return bone.visible; })) break;
        auto skin = bones;
        for (auto& bone : skin) {
            bone.visible = visible;
            // All vertices of a hidden mesh must collapse to the same point.
            if (!visible) bone.skin_asset = bone.model_asset = animation::Player::identity_matrix();
        }
        palette = GodotRenderer::prepare_skin_pose(skin);
    }
}

bool SpacePopulation::pose_live_clips(GodotRenderer& renderer, const std::span<const LiveClipPose> poses,
    const particles::StepExecutor* workers) {
    // PF ablation ladder: the skeletons switch keeps the sampling and the held/hidden bookkeeping (death clones still
    // hide and retire) and skips the palette builds and skin uploads.
    const bool skin_uploads_off = diagnostic_switches::active.skeletons;
    if (render_categories::fighter_experiment()) render_categories::begin_fighter_frame(static_cast<std::uint64_t>(godot::Engine::get_singleton()->get_process_frames()));
    // Keep high-water row capacity, including bone buffers for temporarily absent requests.
    if (prepared_clips_.size() < poses.size()) prepared_clips_.resize(poses.size());
    auto& prepared = prepared_clips_;
    const auto clear = [&] {
        pending_clip_poses_ = {};
        active_clips_.clear();
        for (auto& row : prepared) {
            row.fighter_sample_ms = row.fighter_palette_ms = 0;
            row.player = nullptr;
            row.terminal = row.cached = row.hidden = row.consumed = row.pose = false;
            row.clips = {};
            row.geometry.clear();
            row.sample.bones.clear();
            row.palette = {};
            row.visible_skin = {};
            row.hidden_skin = {};
            row.failure.clear();
        }
    };
    clear();
    clip_effects_.assign(contact_bones_.size(), 0U);
    for (const auto& request : poses) if (request.effects && request.ship < clip_effects_.size()) clip_effects_[request.ship] = 1U;
    // Renderer metadata and request spans are borrowed only until this joined call returns.
    struct ClearScratch {
        const decltype(clear)& reset;
        ~ClearScratch() { reset(); }
    } clear_scratch{clear};
    if (poses.empty()) return true;
    pending_clip_poses_ = poses;
    // Snapshot immutable upload metadata before dispatch. Workers never call Godot.
    for (std::size_t index = 0; index < poses.size(); ++index) {
        const auto& request = poses[index];
        auto& row = prepared[index];
        row.player = request.power_type ? base_power_clip(request.ship, *request.power_type)
            : request.land_type ? land_clip(request.ship, *request.land_type) : live_clip(request.ship, request.alternate);
        if (!row.player || request.ship >= live_retired_.size() || live_retired_[request.ship]) continue;
        row.terminal = live_death_clone_[request.ship] && !request.alternate && request.blend_from == 0.0F
            && request.position.subdivisions != 0 && request.position.position
                >= static_cast<std::uint64_t>(row.player->playable_frames()) * request.position.subdivisions;
        const auto held = held_clips_.find(request.ship);
        row.cached = row.terminal && held != held_clips_.end() && held->second.position == request.position;
        if (!skin_uploads_off && !row.cached) row.clips = piece_index_.clips(request.ship);
        row.consumed = workers && !row.clips.empty();
        if (!row.terminal || row.cached) continue;
        const auto clips = skin_uploads_off ? piece_index_.clips(request.ship) : row.clips;
        for (const auto piece : piece_index_.pieces(request.ship)) {
            const auto& geometry = pieces_[piece];
            const auto posed = std::find_if(clips.begin(), clips.end(), [&](const auto clip) {
                return live_clip_instances_[clip].entity == geometry.instance.entity_id;
            });
            if (posed == clips.end()) row.geometry.emplace_back(std::span<const std::uint8_t>{}, -1);
            else row.geometry.emplace_back(renderer.skin_geometry_bones_view(geometry.instance.asset_id),
                                           live_clip_instances_[*posed].skin_attachment);
        }
    }
    if (workers) {
        active_clips_.clear();
        auto& active = active_clips_;
        active.reserve(poses.size());
        for (std::size_t index = 0; index < poses.size(); ++index) {
            const auto& row = prepared[index];
            if (row.player && !row.cached && poses[index].ship < live_retired_.size()
                && !live_retired_[poses[index].ship]) active.push_back(index);
        }
        if (!active.empty()) {
            const auto task = [&](const std::size_t index) { prepare_live_clip(active[index]); };
            if (!workers->run(active.size(), std::cref(task))) {
                pending_clip_poses_ = {};
                failure_ = "live clip workers failed";
                return false;
            }
        }
    } else {
        for (std::size_t index = 0; index < poses.size(); ++index) prepare_live_clip(index);
    }
    pending_clip_poses_ = {};
    for (auto& row : prepared) row.geometry.clear();
    // Stable request order controls diagnostics, palette commits and retire requests.
    for (std::size_t index = 0; index < poses.size(); ++index) {
        const auto& request = poses[index];
        auto& row = prepared[index];
        if (!row.failure.empty()) {
            failure_ = "live clip of ship " + std::to_string(request.ship) + ": " + row.failure;
            return false;
        }
        if (row.cached || !row.pose) continue;
        if (render_categories::fighter_experiment() && request.ship < diagnostic_fighters_.size() && diagnostic_fighters_[request.ship]) {
            ++render_categories::fighter_work.clip_samples;
            render_categories::fighter_work.sample_cpu_ms += row.fighter_sample_ms;
            render_categories::fighter_work.palette_cpu_ms += row.fighter_palette_ms;
        }
        auto& bones = row.sample.bones;
        contact_bones_[request.ship] = bones;
        if (row.terminal) held_clips_.insert_or_assign(request.ship,
            HeldClip{request.position, bones, row.hidden});
        else held_clips_.erase(request.ship);
        for (auto& bone : bones) {
            if (bone.visible) continue;
            ++live_clip_hidden_bones_;
            for (animation::Matrix* matrix : {&bone.skin_asset, &bone.model_asset})
                for (std::size_t entry = 0; entry < 12; ++entry) (*matrix)[entry] = 0.0F;
        }
        for (const auto clip : row.clips) {
            const auto& instance = live_clip_instances_[clip];
            const auto attachment = static_cast<std::size_t>(instance.skin_attachment);
            const auto& palette = attachment < bones.size() && (row.visible_skin || row.hidden_skin)
                ? (bones[attachment].visible ? row.visible_skin : row.hidden_skin) : row.palette;
            if (workers && held_poses_.take(instance.entity, instance.asset, palette)) continue;
            const auto posed = workers || palette
                ? renderer.set_prepared_skin_pose(instance.entity, instance.asset, palette)
                : renderer.set_skin_pose(instance.entity, instance.asset, bones);
            if (!posed) {
                failure_ = "entity " + std::to_string(instance.entity) + " live clip pose: "
                    + core::format_diagnostic(posed.error());
                return false;
            }
        }
        ++live_clip_poses_;
    }
    return true;
}

std::optional<SpacePopulation::LiveShipBox> SpacePopulation::live_ship_box(const std::size_t ship) const {
    if (ship >= live_bounds_.size() || ship >= live_transforms_.size() || !live_bounds_[ship] || !live_transforms_[ship]
        || !live_ship_drawn(ship)) {
        return std::nullopt;
    }
    LiveShipBox box{*live_transforms_[ship], live_bounds_[ship]->first, live_bounds_[ship]->second};
    if (ship < live_hull_bounds_.size() && live_hull_bounds_[ship]) {
        box.hull_low = live_hull_bounds_[ship]->first;
        box.hull_high = live_hull_bounds_[ship]->second;
        box.has_hull = true;
    }
    return box;
}

std::optional<SpacePopulation::LiveShipEmitterView> SpacePopulation::live_ship_emitter_assets(const std::size_t ship) const {
    if (!scene_ || ship >= live_decisions_.size() || !live_decisions_[ship]
        || ship >= options_.placed_ships.size()) return std::nullopt;
    const std::size_t decision = *live_decisions_[ship];
    if (decision >= decisions_.size() || decisions_[decision].scene_ordinal >= scene_->placements.size()) return std::nullopt;
    LiveShipEmitterView view;
    view.placement = &scene_->placements[decisions_[decision].scene_ordinal];
    view.hardpoints = decisions_[decision].hardpoints;
    view.death_clone = options_.placed_ships[ship].death_clone;
    if (!view.death_clone && ship < live_damage_stages_.size() && live_damage_stages_[ship]) {
        view.alternate = live_alternates_[ship];
        view.alternate_fell = live_alternate_fell_[ship] != 0;
        view.construction_child = options_.placed_ships[ship].construction;
    }
    if (view.death_clone && domain() == sim::tactical::BattleDomain::land && ship < live_damage_stages_.size()
        && live_damage_stages_[ship]) view.wreck_alternate = live_alternates_[ship];
    view.projectile = options_.placed_ships[ship].projectile_slot;
    view.entity = options_.placed_ships[ship].live_entity;
    // The asset view carries it too, so the emitters' prewarm loads a projectile's idle clip.
    if (view.projectile) {
        const auto playback = projectile_idle_playbacks_.find(options_.placed_ships[ship].object_id);
        if (playback != projectile_idle_playbacks_.end()) view.idle_playback = playback->second;
    }
    view.identity = view.placement;
    if (ship < live_identity_.size() && live_identity_[ship] != ship) {
        if (const scene::Placement* identity = live_placement(live_identity_[ship])) view.identity = identity;
    }
    return view;
}

std::optional<SpacePopulation::PlainSurfaces> SpacePopulation::plain_surfaces(const std::size_t ship) const {
    if (!live_ship_drawn(ship) || live_retired_[ship] || ship >= live_bounds_.size() || !live_bounds_[ship]) return std::nullopt;
    const auto view = live_ship_emitter_assets(ship);
    if (!view) return std::nullopt;
    const scene::Placement& placement = *view->placement;
    // view->idle_playback says nothing here: every projectile slot has one, clip or not.
    if (!placement.idle_animation.empty() || !view->hardpoints.empty() || live_clip(ship) != nullptr || live_clip(ship, true) != nullptr
        || !piece_index_.clips(ship).empty() || turret_bindings_[ship] || parent_hardpoint_turret_bindings_[ship]
        || !hardpoint_turret_bindings_[ship].empty() || !live_script_hidden_meshes_[ship].empty()) return std::nullopt;
    const auto listed = piece_index_.listed(ship);
    if (listed.empty()) return std::nullopt;
    for (const std::size_t index : listed) {
        const GatedInstance& piece = pieces_[index];
        if (piece.gate || piece.shield || piece.cloak || piece.alternate || piece.blast_charged) return std::nullopt;
        const auto pass = passes_.find(piece.instance.asset_id);
        if (pass == passes_.end() || pass->second != RenderPass::transparent) return std::nullopt;
        for (const auto& animated : animated_instances_) if (animated.entity == piece.instance.entity_id) return std::nullopt;
    }
    const auto& [low, high] = *live_bounds_[ship];
    float squared = 0.0F;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const float reach = std::max(std::abs(low[axis]), std::abs(high[axis]));
        squared += reach * reach;
    }
    // The bounds are the model's own; its place brings the scale. The thousandth covers the rounding on the way.
    const float scale = static_cast<float>(placement.scale_raw) / static_cast<float>(sim::math::Fixed::scale);
    const float reach = std::sqrt(squared) * std::abs(scale) * 1.001F;
    if (!std::isfinite(reach) || !(reach > 0.0F)) return std::nullopt;
    return PlainSurfaces{reach, placement.effects.empty() && !placement.particle_root && !placement.attachment_owner};
}

bool SpacePopulation::place_plain_model(const LivePose& pose, PlainModel& placed) const {
    const auto transform = live_transform(pose);
    if (!transform) return false;
    placed.transform = *transform;
    placed.pieces.clear();
    for (const std::size_t index : piece_index_.listed(pose.ship)) {
        const GatedInstance& piece = pieces_[index];
        const auto world = sim::math::compose(*transform, piece.local);
        if (!world) return false;
        placed.pieces.push_back(piece.instance);
        placed.pieces.back().fixed_transform = source_to_render(world.value());
    }
    return true;
}

bool SpacePopulation::move_plain_model(const std::size_t ship, const sim::math::Vec3& position, PlainModel& placed) const {
    const auto listed = piece_index_.listed(ship);
    if (listed.size() != placed.pieces.size()) return false;
    // A placement's position is its transform's last column, and only that column of the composed frame reads it.
    placed.transform.rows[0][3] = position.x;
    placed.transform.rows[1][3] = position.y;
    placed.transform.rows[2][3] = position.z;
    for (std::size_t slot = 0; slot < listed.size(); ++slot) {
        const auto& local = pieces_[listed[slot]].local.rows;
        sim::math::Vec3 origin = position;
        if (local[0][3].raw() != 0 || local[1][3].raw() != 0 || local[2][3].raw() != 0) {
            const auto point = sim::math::transform_point(placed.transform, {local[0][3], local[1][3], local[2][3]});
            if (!point) return false;
            origin = point.value();
        }
        sim::math::Mat3x4 moved = sim::math::identity_matrix();
        moved.rows[0][3] = origin.x;
        moved.rows[1][3] = origin.y;
        moved.rows[2][3] = origin.z;
        moved = source_to_render(moved);
        for (std::size_t row = 0; row < 3; ++row) placed.pieces[slot].fixed_transform.rows[row][3] = moved.rows[row][3];
    }
    return true;
}

bool SpacePopulation::listing_loads(const GodotRenderer& renderer, const std::size_t ship) const {
    return std::ranges::any_of(piece_index_.listed(ship),
        [&](const std::size_t index) { return renderer.listing_loads(pieces_[index].instance.asset_id); });
}

const scene::Placement* SpacePopulation::live_placement(const std::size_t ship) const noexcept {
    if (!scene_ || ship >= live_decisions_.size() || !live_decisions_[ship]) return nullptr;
    const std::size_t decision = *live_decisions_[ship];
    if (decision >= decisions_.size() || decisions_[decision].scene_ordinal >= scene_->placements.size()) return nullptr;
    return &scene_->placements[decisions_[decision].scene_ordinal];
}

void SpacePopulation::bind_live_identity(const std::size_t ship, const std::size_t identity_ship) {
    if (ship >= live_decisions_.size()) return;
    if (ship >= live_identity_.size()) {
        const std::size_t known = live_identity_.size();
        live_identity_.resize(live_decisions_.size());
        for (std::size_t index = known; index < live_identity_.size(); ++index) live_identity_[index] = index;
    }
    // Unchanged: a spin-away craft rebinds the same slot every frame. UnitEmitters replans only when the entity
    // changes (as for a physical rebind in BASE), so an identity change under the same entity keeps its seeds.
    if (live_identity_[ship] == identity_ship) return;
    live_identity_[ship] = identity_ship;
    // An animated hull starts its idle clip at a frame hashed from its slot's placement: the identity slot's.
    const scene::Placement* identity = live_placement(identity_ship);
    if (identity == nullptr) return;
    for (const auto& [idle_index, idle_ship] : idle_live_ships_) {
        if (idle_ship != ship) continue;
        IdlePlacement& idle = idle_placements_[idle_index];
        const auto start = placement_start_frame(*identity, clips_[idle.clip]->playable_frames());
        if (idle.start_frame == start) continue;
        idle.start_frame = start;
        schedule_arrival_sample();
    }
}

const animation::Player* SpacePopulation::live_build_clip(const std::size_t ship) const noexcept {
    if (ship >= options_.placed_ships.size()) return nullptr;
    const auto& slot = options_.placed_ships[ship];
    if (!slot.construction || slot.death_clone || slot.projectile_slot || slot.placement_preview) return nullptr;
    const auto* clip = live_clip(ship);
    return clip && clip->playable_frames() ? clip : nullptr;
}

std::optional<SpacePopulation::LiveShipEmitterView> SpacePopulation::live_ship_emitter_view(const std::size_t ship) const {
    if (!live_ship_drawn(ship) || live_retired_[ship]) return std::nullopt;
    const std::size_t decision = *live_decisions_[ship];
    if (render_categories::ablation == "fighter-all" && ship < diagnostic_fighters_.size() && diagnostic_fighters_[ship]) return std::nullopt;
    auto assets = live_ship_emitter_assets(ship);
    if (!assets) return std::nullopt;
    LiveShipEmitterView& view = *assets;
    if (decision < hardpoint_states_.size()) view.states = hardpoint_states_[decision];
    if (live_shown_[ship] && ship < live_transforms_.size()) view.model_to_world = live_transforms_[ship];
    view.build_clip = live_build_clip(ship);
    view.land_construction = view.build_clip && domain() == sim::tactical::BattleDomain::land;
    view.land_stage = view.alternate && domain() == sim::tactical::BattleDomain::land;
    if (!view.build_clip && !view.death_clone && ship < clip_effects_.size() && clip_effects_[ship]) {
        view.build_clip = live_clip(ship);
        view.attack_clip = view.build_clip != nullptr;
    }
    // pose_live_clips saves these before collapsing hidden bones for the renderer.
    if (view.build_clip && view.model_to_world && ship < contact_bones_.size()) view.build_bones = contact_bones_[ship];
    return view;
}

// The emitter proxies read the live root, while the mesh pieces have already
// been copied into this frame's render snapshot. Move both for this pose only.
void SpacePopulation::shift_live_projectiles(const std::span<const ProjectileShift> shifts,
    const std::span<sim::RenderInstance> instances) {
    particles::lane::guard_main();
    const auto translate = [](sim::math::Mat3x4& frame, const sim::math::Vec3& offset) {
        auto& m = frame.rows;
        sim::math::Vec3 moved;
        if (!sim::math::try_add(m[0][3], offset.x, moved.x) || !sim::math::try_add(m[1][3], offset.y, moved.y)
            || !sim::math::try_add(m[2][3], offset.z, moved.z)) return false;
        m[0][3] = moved.x;
        m[1][3] = moved.y;
        m[2][3] = moved.z;
        return true;
    };
    std::map<sim::EntityId, sim::math::Vec3> pieces;
    for (const auto& [ship, offset] : shifts) {
        if (!live_ship_drawn(ship) || !options_.placed_ships[ship].projectile_slot
            || !live_shown_[ship] || !live_transforms_[ship]) continue;
        const auto x = scene::fixed_from_binary32(offset.x), y = scene::fixed_from_binary32(offset.y);
        const auto z = scene::fixed_from_binary32(offset.z), minus_y = scene::fixed_from_binary32(-offset.y);
        if (!x || !y || !z || !minus_y || !translate(*live_transforms_[ship], {x.value(), y.value(), z.value()})) continue;
        for (const auto entity : live_ship_entities(ship))
            pieces.emplace(entity, sim::math::Vec3{x.value(), z.value(), minus_y.value()});
    }
    for (auto& instance : instances) {
        const auto at = pieces.find(instance.entity_id);
        if (at != pieces.end()) translate(instance.fixed_transform, at->second);
    }
}

std::optional<sim::math::Mat3x4> SpacePopulation::live_transform(const LivePose& pose) const {
    if (!live_ship_drawn(pose.ship) || live_retired_[pose.ship]) return std::nullopt;
    const scene::Placement& placement = scene_->placements[decisions_[*live_decisions_[pose.ship]].scene_ordinal];
    const auto scale = ui::beacon_display_scale(sim::math::Fixed::from_raw(placement.scale_raw),
                                                options_.placed_ships[pose.ship].beacon_model, domain());
    if (!scale) return std::nullopt;
    auto transform = live_unit_transform(pose.position, pose.yaw_degrees, pose.pitch_degrees, pose.roll_degrees, *scale);
    if (!transform) return std::nullopt;
    return transform.value();
}

std::optional<SpacePopulation::LiveBoneFrame> SpacePopulation::live_bone_frame(
    const sim::EntityId entity, const std::uint32_t bone, const std::span<const std::size_t> retiring,
    const LivePose* root_pose) const {
    const auto found = contact_live_ships_.find(entity);
    if (found == contact_live_ships_.end()) return std::nullopt;
    const std::size_t ship = found->second;
    if (std::find(retiring.begin(), retiring.end(), ship) != retiring.end()) return std::nullopt;
    if (!live_ship_drawn(ship) || live_retired_[ship] || !live_transforms_[ship]
        || options_.placed_ships[ship].live_entity != entity
        || bone >= contact_bones_[ship].size()) return std::nullopt;
    const auto& posed = contact_bones_[ship][bone];
    const auto local = particles::fixed_model_frame(posed.model_asset, scene::fixed_from_binary32);
    if (!local) return std::nullopt;
    if (root_pose && root_pose->ship != ship) return std::nullopt;
    const auto root = root_pose ? live_transform(*root_pose) : live_transforms_[ship];
    if (!root) return std::nullopt;
    const auto world = sim::math::compose(*root, *local);
    if (!world) return std::nullopt;
    return LiveBoneFrame{world.value(), posed.visible};
}

std::optional<SpacePopulation::CloneBoneFrame> SpacePopulation::clone_bone_frame(const sim::EntityId unit,
    const std::string_view bone, const std::span<const std::size_t> retiring) const {
    const auto found = contact_live_ships_.find(unit);
    if (found == contact_live_ships_.end()) return std::nullopt;
    const std::size_t ship = found->second;
    if (!live_ship_drawn(ship) || live_retired_[ship] || !live_death_clone_[ship] || !live_transforms_[ship]
        || options_.placed_ships[ship].live_entity != unit
        || std::find(retiring.begin(), retiring.end(), ship) != retiring.end()) return std::nullopt;
    const auto* player = live_clip(ship);
    if (const auto index = player ? player->bone_index(bone) : std::nullopt)
        if (const auto posed = live_bone_frame(unit, *index, retiring)) return CloneBoneFrame{*posed, true};
    return CloneBoneFrame{{*live_transforms_[ship], true}, false};
}

bool SpacePopulation::prepare_live_transforms(const std::span<const LivePose> poses, const particles::StepExecutor& workers) {
    // Each job owns a contiguous range. Publication and transform errors stay in pose order.
    constexpr std::size_t block_size = 16;
    prepared_transforms_.resize(poses.size());
    const auto task = [&](const std::size_t block) {
        const auto first = block * block_size;
        const auto last = std::min(first + block_size, poses.size());
        for (auto index = first; index < last; ++index) prepared_transforms_[index] = live_transform(poses[index]);
    };
    return workers.run((poses.size() + block_size - 1) / block_size, std::cref(task));
}

bool SpacePopulation::pose_live(const std::span<const LivePose> poses, const particles::StepExecutor* workers) {
    particles::lane::guard_main(); // L1.2: counts a main-thread call while a lane job owns this state; never aborts
    // Only a ship the last frame showed holds a transform (a retirement resets its own), so
    // the other pooled slots are not rewritten each frame.
    for (std::size_t ship = 0; ship < std::min(live_shown_.size(), live_transforms_.size()); ++ship) {
        if (live_shown_[ship]) live_transforms_[ship].reset();
    }
    std::fill(live_shown_.begin(), live_shown_.end(), false);
    posed_ships_.clear();
    posed_known_ = true;
    std::fill(live_defend_.begin(), live_defend_.end(), false);
    if (!live_domes_.empty()) live_domes_.clear();
    std::fill(live_stealth_.begin(), live_stealth_.end(), false);
    std::fill(live_blast_charging_.begin(), live_blast_charging_.end(), false);
    std::fill(live_blast_charged_.begin(), live_blast_charged_.end(), false);
    if (workers && !prepare_live_transforms(poses, *workers)) {
        failure_ = "live transform workers failed";
        return false;
    }
    const bool land = domain() == sim::tactical::BattleDomain::land;
    for (std::size_t pose_index = 0; pose_index < poses.size(); ++pose_index) {
        const LivePose& pose = poses[pose_index];
        if (!live_ship_drawn(pose.ship) || live_retired_[pose.ship]) continue;
        // A reusable land slot must only report this occupant's submitted angles.
        if (land) {
            if (auto& binding = turret_bindings_[pose.ship]) binding->applied.reset();
            for (auto& entry : hardpoint_turret_bindings_[pose.ship]) entry.second.applied.reset();
        }
        // BP-43/IS-09: emitter state and fog opacity belong to the occupying unit,
        // rather than the placeholder identity used when the model slot was composed.
        if (pose.entity != sim::invalid_entity_id) options_.placed_ships[pose.ship].live_entity = pose.entity;
        if (render_categories::fighter_experiment() && pose.entity != sim::invalid_entity_id) {
            if (pose.ship < diagnostic_fighters_.size() && diagnostic_fighters_[pose.ship]) render_categories::fighter_entities.insert(pose.entity);
            else render_categories::fighter_entities.erase(pose.entity);
        }
        const std::size_t decision = *live_decisions_[pose.ship];
        const auto transform = workers ? prepared_transforms_[pose_index] : live_transform(pose);
        if (!transform) {
            failure_ = "live unit " + std::to_string(options_.placed_ships[pose.ship].live_entity)
                + ": its transform leaves the Q24 range";
            return false;
        }
        live_transforms_[pose.ship] = *transform;
        if (pose.ship >= contact_ship_entity_.size())
            contact_ship_entity_.resize(live_shown_.size(), sim::invalid_entity_id);
        if (contact_ship_entity_[pose.ship] != pose.entity) {
            const auto [it, inserted] = contact_live_ships_.try_emplace(pose.entity, pose.ship);
            if (!inserted && it->second != pose.ship) {
                if (it->second < contact_ship_entity_.size() && contact_ship_entity_[it->second] == pose.entity)
                    contact_ship_entity_[it->second] = sim::invalid_entity_id;
                it->second = pose.ship;
            }
            contact_ship_entity_[pose.ship] = pose.entity;
        }
        live_shown_[pose.ship] = true;
        live_pieces_later_[pose.ship] = pose.pieces_later;
        posed_ships_.push_back(pose.ship);
        live_defend_[pose.ship] = pose.defend_active;
        if (pose.dome_upgraded) live_domes_.insert_or_assign(pose.ship, *pose.dome_upgraded);
        live_stealth_[pose.ship] = pose.stealth_active;
        live_blast_charging_[pose.ship] = pose.blast_charging;
        live_blast_charged_[pose.ship] = pose.blast_charged;
        std::optional<std::uint32_t> alternate;
        if (pose.construction_hull) {
            alternate = presentation::ui::construction_alternate(*pose.construction_hull, live_alternate_counts_[pose.ship]);
        } else if (live_damage_stages_[pose.ship]) {
            alternate = presentation::ui::admitted_alternate(pose.damage_alternate, live_highest_alternate(pose.ship));
        }
        if (alternate && *alternate != live_alternates_[pose.ship]) {
            live_alternate_fell_[pose.ship] = *alternate < live_alternates_[pose.ship];
            live_alternates_[pose.ship] = *alternate;
        }
        auto& states = hardpoint_states_[decision];
        for (std::size_t index = 0; index < pose.hardpoints.size() && index < states.size(); ++index) {
            if (states[index] != pose.hardpoints[index] && pose.ship < live_script_hidden_meshes_.size()) {
                for (const auto piece_index : piece_index_.pieces(pose.ship)) {
                    const auto& piece = pieces_[piece_index];
                    if (piece.gate && piece.gate->hardpoint == index && piece.model_mesh)
                        live_script_hidden_meshes_[pose.ship].erase(*piece.model_mesh);
                }
            }
            states[index] = pose.hardpoints[index];
        }
    }
    return true;
}

bool SpacePopulation::compose_live_pieces(const particles::StepExecutor* workers) {
    FrameTimer compose_timer(trace_frames_ ? &compose_ms_ : nullptr);
    gather_frame_pieces();
    if (!space::compose_population_pieces(std::span<GatedInstance>(pieces_), frame_pieces_, live_transforms_,
            compose_errors_, workers, source_to_render, contact_bones_)) {
        failure_ = "live piece pose workers failed";
        return false;
    }
    // Ordered error selection keeps diagnostics independent of worker order.
    for (std::size_t index = 0; index < compose_errors_.size(); ++index) {
        if (compose_errors_[index] == 0) continue;
        failure_ = "live unit " + std::to_string(options_.placed_ships[*pieces_[frame_pieces_[index]].live].live_entity)
            + ": a piece transform leaves the Q24 range";
        return false;
    }
    compose_timer.finish();
    refresh_instances(workers, true);
    return true;
}

void SpacePopulation::pose_land_treads(GodotRenderer& renderer) {
    const auto real = [](sim::math::Fixed value) {
        return static_cast<double>(value.raw()) / sim::math::Fixed::scale;
    };
    for (auto& [ship, tracks] : land_treads_) {
        if (live_retired_[ship] || !live_shown_[ship] || !live_transforms_[ship]) {
            for (auto& track : tracks) track.motion.previous.reset();
            continue;
        }
        const auto& rows = live_transforms_[ship]->rows;
        // The placement rotation maps model -Y to the unit's heading.
        const double x = -real(rows[0][1]), y = -real(rows[1][1]);
        const double scale = std::hypot(x, y, real(rows[2][1]));
        const animation::land_treads::Sample sample{real(rows[0][3]), real(rows[1][3]), std::atan2(y, x)};
        for (auto& track : tracks) {
            if (scale == 0 || live_script_hidden_meshes_[ship].contains(track.mesh)) {
                track.motion.previous.reset();
                continue;
            }
            if (const auto offset = track.motion.advance(track.drive, options_.placed_ships[ship].live_entity, sample, scale))
                renderer.set_tread_offset(track.piece, *offset);
        }
    }
}

std::span<const sim::EntityId> SpacePopulation::live_hull_entities(const std::size_t ship) const {
    return piece_index_.entities(ship, true);
}

std::span<const sim::EntityId> SpacePopulation::live_ship_entities(const std::size_t ship) const {
    return piece_index_.entities(ship);
}

void SpacePopulation::set_live_opacity(GodotRenderer& renderer, const std::size_t ship, const float opacity) {
    particles::lane::guard_main(); // L1.2: counts a main-thread call while a lane job owns this state; never aborts
    if (!piece_index_.opacity_changed(ship, opacity)) return;
    renderer.set_object_opacity(piece_index_.entities(ship), opacity);
}

void SpacePopulation::set_live_colour(GodotRenderer& renderer, const std::size_t ship,
                                      const std::optional<std::array<std::uint8_t, 3>>& colour) {
    for (const auto index : piece_index_.pieces(ship)) {
        auto& piece = pieces_[index];
        if (!piece.colorizable) continue;
        piece.colour = colour;
        if (colour) renderer.set_unit_colorization(piece.instance.entity_id,
            {(*colour)[0] / 255.0F, (*colour)[1] / 255.0F, (*colour)[2] / 255.0F});
        else renderer.clear_unit_colorization(piece.instance.entity_id);
    }
}

void SpacePopulation::prepare_fog_model_capture() {
    fog_drawn_entities_.clear();
    fog_drawn_entities_.reserve(instances_.size());
    for (const auto& instance : instances_) fog_drawn_entities_.push_back(instance.entity_id);
    std::sort(fog_drawn_entities_.begin(), fog_drawn_entities_.end());
}

bool SpacePopulation::remember_fog_model(GodotRenderer& renderer, const sim::EntityId entity,
                                         const std::size_t ship, const std::span<const animation::BonePose> neutral_pose,
                                         const std::optional<std::array<float, 3>> neutral_colour,
                                         const std::optional<std::uint32_t> initial_stage) {
    const bool initial = initial_stage.has_value();
    if (!live_ship_drawn(ship)) return true;
    const auto& placement = scene_->placements[decisions_[*live_decisions_[ship]].scene_ordinal];
    if (initial && !placement.transform) return true;
    if (initial && ship < idle_stale_ships_.size() && idle_stale_ships_[ship]) {
        // The copy takes the pose of a ship that was never drawn: bring it to the last sample first.
        idle_stale_ships_[ship] = 2;
        pose_stale_idle(renderer, nullptr);
    }
    if (!send_held_poses(renderer)) return false; // the copies below take the poses the renderer has
    auto& saved = fog_models_[entity];
    std::vector<const GatedInstance*> shown;
    for (const auto index : piece_index_.pieces(ship)) {
        const auto& piece = pieces_[index];
        if (piece.shield) continue;
        if (initial) {
            // Battle-start knowledge cannot expose a later hidden damage, cloak,
            // construction or ability state. Ordinary loss-of-sight copies below
            // still retain exactly the previously submitted art. A known empty
            // pad starts, and so is remembered, as its destroyed model (WBS-04).
            if (piece.cloak || piece.cloak_shown || piece.blast_charged || (piece.alternate && *piece.alternate != *initial_stage)
                || (piece.gate && piece.gate->art != HardpointGate::Art::attached_model)) continue;
            shown.push_back(&piece);
            continue;
        }
        // Copy the submitted alternate and damage art, never an unshown piece.
        if (std::binary_search(fog_drawn_entities_.begin(), fog_drawn_entities_.end(),
                piece.instance.entity_id)) shown.push_back(&piece);
    }
    std::vector<FogPiece> next;
    next.reserve(shown.size());
    std::set<sim::EntityId> reused;
    const auto discard_new = [&] {
        for (const auto& piece : next) {
            if (reused.contains(piece.instance.entity_id)) continue;
            renderer.forget_instance_pose(piece.instance.entity_id);
            static_cast<void>(renderer.release(piece.instance.asset_id));
        }
    };
    for (const auto* piece : shown) {
        auto old = std::find_if(saved.begin(), saved.end(), [&](const FogPiece& copy) {
            return copy.source == piece->instance.entity_id && copy.instance.asset_id == piece->instance.asset_id;
        });
        sim::RenderInstance copy = piece->instance;
        if (initial) {
            const auto transform = sim::math::compose(placement.transform->matrix, piece->local);
            if (!transform) {
                failure_ = "initial fog model: piece transform leaves the Q24 range";
                discard_new();
                return false;
            }
            copy.fixed_transform = source_to_render(transform.value());
        }
        if (old != saved.end()) {
            copy.entity_id = old->instance.entity_id;
            reused.insert(copy.entity_id);
        } else {
            if (auto retained = renderer.retain(copy.asset_id); !retained) {
                failure_ = core::format_diagnostic(retained.error());
                discard_new();
                return false;
            }
            copy.entity_id = next_fog_piece_++;
        }
        renderer.copy_instance_pose(piece->instance.entity_id, copy.entity_id, 0.5F); // FW-26
        // Only the last shown sample may supply a frozen belt phase. A
        // battle-start memory and a new reinforcement both start at zero.
        if (const auto tracks = land_treads_.find(ship); tracks != land_treads_.end())
            for (const auto& track : tracks->second)
                if (track.piece == piece->instance.entity_id)
                    renderer.set_tread_offset(copy.entity_id, initial ? std::array<float, 2>{} : track.motion.offset(track.drive));
        // The copy's native light scale replaces transient live lighting such as nebula tint.
        renderer.set_light_scale(copy.entity_id, {0.5F, 0.5F, 0.5F});
        next.push_back({piece->instance.entity_id, copy, piece->alternate, neutral_colour});
        if (neutral_colour) renderer.set_unit_colorization(copy.entity_id, *neutral_colour);
        // FW-30: the pose is for every skinned piece of the object's own model, its damage decals and engine meshes too.
        // An attached hardpoint model has other bones. A type with faction clips (WBP-55) has live clip pieces, others idle ones.
        const auto own_clip = [&] {
            if (piece->gate && piece->gate->art == HardpointGate::Art::attached_model) return false;
            const auto entity_id = piece->instance.entity_id;
            const auto live = piece_index_.clips(ship);
            return std::any_of(live.begin(), live.end(), [&](const std::size_t clip) {
                return live_clip_instances_[clip].entity == entity_id;
            }) || std::any_of(animated_instances_.begin(), animated_instances_.end(), [&](const auto& animated) {
                return animated.entity == entity_id;
            });
        };
        if (!neutral_pose.empty() && own_clip()) {
            if (auto posed = renderer.set_skin_pose(copy.entity_id, copy.asset_id, neutral_pose); !posed) {
                failure_ = core::format_diagnostic(posed.error());
                discard_new();
                return false;
            }
        }
    }
    bool released_old = false;
    for (const auto& old : saved) {
        if (reused.contains(old.instance.entity_id)) continue;
        renderer.forget_instance_pose(old.instance.entity_id);
        static_cast<void>(renderer.release(old.instance.asset_id));
        released_old = true;
    }
    if (released_old) prune_effect_clock_assets(effect_clock_assets_, renderer.resources());
    saved = std::move(next);
    return true;
}

void SpacePopulation::draw_fog_models(GodotRenderer& renderer, const live::FogGhosts& memory,
                                      std::vector<sim::RenderInstance>& output) {
    bool released = false;
    for (auto entry = fog_models_.begin(); entry != fog_models_.end();) {
        const auto state = memory.states().find(entry->first);
        if (state == memory.states().end()) {
            for (const auto& piece : entry->second) {
                renderer.forget_instance_pose(piece.instance.entity_id);
                static_cast<void>(renderer.release(piece.instance.asset_id));
                released = true;
            }
            entry = fog_models_.erase(entry);
        } else {
            if (state->second.ghost) {
                for (const auto& piece : entry->second) output.push_back(piece.instance);
            }
            ++entry;
        }
    }
    if (released) prune_effect_clock_assets(effect_clock_assets_, renderer.resources());
}

std::size_t SpacePopulation::fog_model_pieces(const sim::EntityId entity) const noexcept {
    const auto entry = fog_models_.find(entity);
    return entry == fog_models_.end() ? 0 : entry->second.size();
}

std::optional<std::uint32_t> SpacePopulation::fog_model_alternate(const sim::EntityId entity) const noexcept {
    const auto entry = fog_models_.find(entity);
    if (entry == fog_models_.end()) return std::nullopt;
    const auto piece = std::find_if(entry->second.begin(), entry->second.end(), [](const FogPiece& copy) { return copy.alternate.has_value(); });
    return piece == entry->second.end() ? std::nullopt : piece->alternate;
}

std::optional<std::array<float, 3>> SpacePopulation::fog_model_neutral_colour(const sim::EntityId entity) const noexcept {
    const auto entry = fog_models_.find(entity);
    return entry == fog_models_.end() || entry->second.empty() ? std::nullopt : entry->second.front().neutral_colour;
}

void SpacePopulation::set_shield_time(GodotRenderer& renderer, const float seconds) {
    for (const sim::AssetId asset : shield_assets_) {
        if (std::find(uploaded_.begin(), uploaded_.end(), asset) == uploaded_.end()) continue;
        // A translated shield reads the clock of all translated surfaces and has no value of this name. Asked each time, so that
        // it follows the surface when that is drawn the other way later.
        if (renderer.translated_asset(asset)) continue;
        if (auto set = renderer.set_material_scalar(asset, meshshield_time_binding, seconds); !set) {
            upload_failures_.push_back("shield shell " + std::to_string(asset) + " clock: "
                                       + core::format_diagnostic(set.error()));
        }
    }
}

void SpacePopulation::retire_live_ship(GodotRenderer& renderer, const std::size_t ship, const bool reusable) {
    particles::lane::guard_main(); // L1.2: counts a main-thread call while a lane job owns this state; never aborts
    if (ship >= live_retired_.size() || live_retired_[ship]) return;
    live_retired_[ship] = true;
    if (const auto tracks = land_treads_.find(ship); tracks != land_treads_.end()) {
        if (reusable) {
            for (auto& track : tracks->second) track.motion = {};
        } else land_treads_.erase(tracks);
    }
    std::set<sim::AssetId> dropped;
    std::set<sim::EntityId> entities;
    for (const std::size_t index : piece_index_.pieces(ship)) {
        const GatedInstance& piece = pieces_[index];
        renderer.forget_instance_pose(piece.instance.entity_id);
        dropped.insert(piece.instance.asset_id);
        entities.insert(piece.instance.entity_id);
    }
    if (reusable) {
        auto& parked = parked_ships_[ship];
        for (const auto index : piece_index_.pieces(ship)) parked.pieces.push_back(pieces_[index]);
        for (const auto index : piece_index_.clips(ship)) parked.clips.push_back(live_clip_instances_[index]);
        for (const auto& animated : animated_instances_)
            if (entities.contains(animated.entity)) parked.animated.push_back(animated);
    }
    std::erase_if(pieces_, [&](const GatedInstance& piece) { return piece.live == ship; });
    std::erase_if(live_clip_instances_, [&](const LiveClipInstance& instance) { return instance.ship == ship; });
    std::erase_if(animated_instances_, [&](const AnimatedInstance& instance) { return entities.contains(instance.entity); });
    if (!reusable) {
        // The population caches each immutable player by model, clip and rate rule.
        // Other ships and future arrivals can still use either index after this wreck fades.
        live_clips_[ship].reset();
        live_alternate_clips_[ship].reset();
        capture_clips_.erase(ship);
        base_power_clips_.erase(ship);
    }
    held_clips_.erase(ship);
    std::vector<animation::BonePose>{}.swap(contact_bones_[ship]);
    live_transforms_[ship].reset();
    std::erase_if(contact_live_ships_, [&](const auto& entry) { return entry.second == ship; });
    if (ship < contact_ship_entity_.size()) contact_ship_entity_[ship] = sim::invalid_entity_id;
    if (ship < live_script_hidden_meshes_.size()) live_script_hidden_meshes_[ship].clear();
    live_shown_[ship] = false;
    piece_index_.reset_opacity(ship);
    // Uploads are shared by model and surface: another clone of the same type keeps them.
    for (const GatedInstance& piece : pieces_) dropped.erase(piece.instance.asset_id);
    for (const auto& [slot, parked] : parked_ships_) {
        static_cast<void>(slot);
        for (const auto& piece : parked.pieces) dropped.erase(piece.instance.asset_id);
    }
    for (const sim::AssetId asset : dropped) {
        static_cast<void>(renderer.release(asset));
        std::erase(uploaded_, asset);
        passes_.erase(asset);
        ++live_released_assets_;
    }
    if (!dropped.empty()) prune_effect_clock_assets(effect_clock_assets_, renderer.resources());
    rebuild_piece_index();
    refresh_instances();
}

void SpacePopulation::rest_live_ship(GodotRenderer& renderer, const std::size_t ship) {
    bool contacts = false;
    for (const auto index : piece_index_.clips(ship)) {
        const auto& instance = live_clip_instances_[index];
        const auto rest = clip_rest_.find(instance.asset);
        if (rest == clip_rest_.end()) continue;
        if (auto posed = renderer.set_skin_pose(instance.entity, instance.asset, rest->second); !posed)
            upload_failures_.push_back("entity " + std::to_string(instance.entity) + " copy rest pose: "
                                       + core::format_diagnostic(posed.error()));
        // The weapon and effect points follow the drawn pose, so they start at rest too.
        if (!contacts && ship < contact_bones_.size()) contact_bones_[ship] = rest->second;
        contacts = true;
    }
}

void SpacePopulation::restore_live_ship(GodotRenderer& renderer, const std::size_t ship) {
    const auto parked = parked_ships_.find(ship);
    if (parked == parked_ships_.end()) return;
    // Room first: a refused allocation leaves all three lists as they were, in order.
    space::reserve_geometric(pieces_, pieces_.size() + parked->second.pieces.size());
    space::reserve_geometric(live_clip_instances_, live_clip_instances_.size() + parked->second.clips.size());
    space::reserve_geometric(animated_instances_, animated_instances_.size() + parked->second.animated.size());
    for (const auto& piece : parked->second.pieces) {
        if (!piece.colour) continue;
        const auto& rgb = *piece.colour;
        renderer.set_unit_colorization(piece.instance.entity_id, {static_cast<float>(rgb[0]) / 255.0F,
            static_cast<float>(rgb[1]) / 255.0F, static_cast<float>(rgb[2]) / 255.0F});
    }
    pieces_.insert(pieces_.end(), parked->second.pieces.begin(), parked->second.pieces.end());
    live_clip_instances_.insert(live_clip_instances_.end(), parked->second.clips.begin(), parked->second.clips.end());
    animated_instances_.insert(animated_instances_.end(), parked->second.animated.begin(), parked->second.animated.end());
    const bool idle = !parked->second.animated.empty();
    parked_ships_.erase(parked);
    std::sort(animated_instances_.begin(), animated_instances_.end(), [](const auto& left, const auto& right) {
        return left.entity < right.entity;
    });
    // Reuse preserves the original compose identities and submission order.
    std::sort(pieces_.begin(), pieces_.end(), [](const auto& left, const auto& right) {
        return left.instance.entity_id < right.instance.entity_id;
    });
    std::sort(live_clip_instances_.begin(), live_clip_instances_.end(), [](const auto& left, const auto& right) {
        return left.entity < right.entity;
    });
    live_retired_[ship] = false;
    live_shown_[ship] = false;
    held_clips_.erase(ship);
    if (idle) schedule_arrival_sample();
    rebuild_piece_index();
}


} // namespace eawr::presentation::godot_backend
