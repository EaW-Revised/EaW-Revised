#include "eawr/core/load_profile.hpp"
#include "battle_effects.hpp"
#include "frame_timer.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/presentation/live/ability_blasts.hpp"
#include "eawr/presentation/render_categories.hpp"
#include "eawr/presentation/particles/contact_frame.hpp"
#include "eawr/presentation/particles/step_clock.hpp"
#include "eawr/presentation/space/debris.hpp"
#include "eawr/presentation/space/event_snapshot_cache.hpp"
#include "eawr/presentation/space/snapshot_index.hpp"

#include "eawr/presentation/space/space.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/start.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <new>
#include <set>
#include <unordered_map>
#include <utility>

#include "battle_effects_internal.hpp"

namespace eawr::presentation::godot_backend {
using namespace godot;
namespace tactical = sim::tactical;
using namespace battle_effects_detail;

namespace {

// Main-thread presentation provenance; nested event scopes restore the previous owner.
bool fighter_effect_context{};
struct FighterEffectScope final {
    bool previous{fighter_effect_context};
    explicit FighterEffectScope(const sim::EntityId entity) {
        fighter_effect_context = render_categories::fighter_experiment() && render_categories::fighter_entities.contains(entity);
    }
    ~FighterEffectScope() { fighter_effect_context = previous; }
};

// A detached effect that never reports finished is released after this many further samples.
constexpr std::uint32_t drain_limit_frames = 334; // 10 s of the particles' clock
// The report keeps this many placed shield hits.
constexpr std::size_t shield_sample_limit = 64;
[[nodiscard]] space::Vec3d dvec(const V value) { return {value.x, value.y, value.z}; }

// WPJ-40: terminal decorations outside the view are not created.
[[nodiscard]] bool terminal_in_frustum(const V position, const FixedCamera& camera) {
    const auto dot = [](const V a, const V b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    const auto cross = [](const V a, const V b) {
        return V{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
    };
    const auto normal = [&](const V value) {
        const float length = std::sqrt(dot(value, value));
        return length > 0.0F ? scale(value, 1.0F / length) : V{};
    };
    const V eye = vec(space::source_from_render(camera.eye));
    const V forward = normal(sub(vec(space::source_from_render(camera.target)), eye));
    const V right = normal(cross(forward, vec(space::source_from_render(camera.up))));
    const V up = cross(right, forward);
    const V relative = sub(position, eye);
    const float depth = dot(relative, forward);
    if (depth < camera.near_plane || depth > camera.far_plane) return false;
    const float height = depth * std::tan(camera.vertical_fov_degrees * 0.5F * 3.14159265358979323846F / 180.0F);
    const float aspect = static_cast<float>(camera.width) / static_cast<float>(std::max(camera.height, 1U));
    return std::abs(dot(relative, up)) <= height && std::abs(dot(relative, right)) <= height * aspect;
}

} // namespace

const std::string* BattleEffects::hit_pick(const std::vector<std::string>& list, const live::HitParticleList kind,
                                           const tactical::CombatEvent& event, const std::optional<std::uint64_t> projectile) {
    if (list.empty()) return nullptr;
    ++(projectile ? hit_picks_by_projectile_ : hit_picks_by_event_);
    return &list[live::hit_particle_pick(projectile.value_or(live::hit_event_key(event)), kind, list.size())];
}

BattleEffects::SpawnOutcome BattleEffects::spawn(const std::string& particle, const std::array<double, 3>& position,
                          const particles::Basis3& basis, const std::string& reason, const std::uint64_t tick,
                          const sim::EntityId owner, const std::uint32_t bone, bool* created) try {
    if (created) *created = false;
    if (particle.empty()) return {SpawnState::skipped};
    ++eligible_effects_;
    const std::string key = reason + ":" + particle;
    const ParticleType* type = particle_type(particle);
    // PS-45: object admission only. An admitted group's later resets/frames keep their own rules.
    if (type != nullptr && !(registry_->detail().global > type->minimum_detail)) {
        ++detail_suppressed_[key];
        return {SpawnState::skipped};
    }
    if (type == nullptr || !type->system) {
        ++spawn_failed_[key]; ++effects_dropped_;
        if (refused_effects_.size() < spawn_log_limit)
            refused_effects_.push_back({tick, birth_, type ? type->lifetime_frames : 0, key,
                particles::EffectRegistry::Refusal::definition_failure});
        return {SpawnState::refused, particles::EffectRegistry::Refusal::definition_failure};
    }
    // #370 re-review 2: one whose lifetime is over by the frame that reaches its tick (a stall,
    // or a session that ran ahead of the first frame) would only be spawned to detach at once.
    if (type->lifetime_frames > 0 && due_ > birth_ && due_ - birth_ >= type->lifetime_frames) {
        ++expired_[key];
        if (spawn_log_.size() < spawn_log_limit) spawn_log_.push_back({tick, key, std::nullopt, std::nullopt, owner, bone});
        return {SpawnState::skipped};
    }
    const auto request_seed = seed_++;
    std::uint64_t* successful{};
    try {
        successful = &spawned_[key];
        static_cast<void>(spawn_failed_[key]);
        if (effects_.size() == effects_.capacity())
            effects_.reserve(effects_.size() < effects_.max_size() / 2 ? (effects_.size() + 1) * 2 : effects_.max_size());
    }
    catch (const std::bad_alloc&) {
        ++spawn_failed_[key]; ++effects_dropped_;
        return {SpawnState::refused, particles::EffectRegistry::Refusal::allocation_failed};
    }
    backend_->set_spawn_context(particle, tick, fighter_effect_context
        || (render_categories::fighter_experiment() && render_categories::fighter_entities.contains(owner)));
    particles::EmitterFrame frame;
    frame.origin = {static_cast<float>(position[0]), static_cast<float>(position[1]), static_cast<float>(position[2])};
    frame.basis = basis;
    auto handle = registry_->spawn_authored(type->system, request_seed, type->surface_at(frame));
    struct Unpublished final {
        particles::EffectRegistry* registry;
        particles::EffectHandle handle;
        ~Unpublished() { if (handle != 0) static_cast<void>(registry->release(handle)); }
    } unpublished{registry_.get(), handle.handle};
    backend_->set_spawn_context({}, 0);
    if (!handle) {
        ++spawn_failed_[key]; ++effects_dropped_;
        try {
            if (refused_effects_.size() < spawn_log_limit)
                refused_effects_.push_back({tick, birth_, type->lifetime_frames, key, handle.refusal, handle.requested_bytes, handle.admitted_bytes});
        } catch (const std::bad_alloc&) { /* Counters and typed outcome still record the refusal. */ }
        return {SpawnState::refused, handle.refusal};
    }
    try {
        if (!registry_->set_frame(handle.handle, frame)) {
            ++spawn_failed_[key];
            return {SpawnState::refused, particles::EffectRegistry::Refusal::definition_failure};
        }
        const std::size_t row = spawn_log_.size() < spawn_log_limit ? spawn_log_.size() : spawn_log_limit;
        if (row < spawn_log_limit) spawn_log_.push_back({tick, key, std::nullopt, frame, owner, bone});
        LiveEffect effect{handle.handle, particle, birth_, 0U, type->lifetime_frames, false, false, row, std::nullopt, 0U, frame};
        if (type->surface) effect.surface_offset = type->surface_offset;
        if (type->attached_to_collision && owner != sim::invalid_entity_id) {
            const auto posed = contact_bones_ ? contact_bones_(owner, bone) : std::nullopt;
            const auto offset = posed ? particles::contact_local_frame(posed->frame, frame) : std::nullopt;
            if (offset) {
                effect.contact = LiveEffect::Contact{owner, bone, *offset, frame, false};
                ++contact_attached_;
                if (!posed->visible) {
                    if (!registry_->stop_emission(effect.handle)) return {SpawnState::fatal};
                    effect.contact->hidden = true;
                    ++contact_hidden_;
                }
            } else {
                ++contact_missing_;
            }
        }
        // Born before the clock's present (a tick the frames had already passed): it catches up.
        bool gone = false;
        for (std::uint64_t sample = birth_; sample < samples_ && !gone;) {
            auto count = particles::EffectRegistry::catchup_folding_default() && samples_ - sample > 2 ? samples_ - sample : 1U;
            count = std::min<std::uint64_t>(count, std::numeric_limits<std::uint32_t>::max() - effect.age);
            if (!effect.detached) count = std::min<std::uint64_t>(count,
                effect.lifetime > effect.age ? effect.lifetime - effect.age : 1U);
            if (count == 0) break;
            if (!step_effect(effect, gone, static_cast<std::uint32_t>(count))) return {SpawnState::fatal};
            sample += count;
            if (gone) unpublished.handle = 0;
        }
        if (!gone) effects_.push_back(std::move(effect));
        max_live_effects_ = std::max<std::uint64_t>(max_live_effects_, effects_.size());
        unpublished.handle = 0;
        ++*successful;
        if (created) *created = true;
        return {SpawnState::spawned};
    } catch (const std::bad_alloc&) {
        ++effects_dropped_;
        return {SpawnState::refused, particles::EffectRegistry::Refusal::allocation_failed};
    }
} catch (const std::bad_alloc&) {
    // The fallback itself must not allocate: names, maps and logs may be exhausted.
    ++effects_dropped_;
    if (created) *created = false;
    return {SpawnState::refused, particles::EffectRegistry::Refusal::allocation_failed};
}

bool BattleEffects::step_effect(LiveEffect& effect, bool& gone, const std::uint32_t elapsed) {
    gone = false;
    auto advanced = registry_->advance(effect.handle, static_cast<float>(elapsed) * particles::step_clock::seconds_per_frame, camera_frame_);
    if (!advanced) {
        failure_ = "battle effect " + effect.particle + ": " + core::format_diagnostic(advanced.error());
        return false;
    }
    after_step(effect, advanced.value(), gone, elapsed);
    return true;
}

void BattleEffects::after_step(LiveEffect& effect, const particles::EffectFrameStats& advanced, bool& gone, const std::uint32_t elapsed) {
    gone = false;
    particles_ += advanced.particles;
    effect.age += elapsed;
    if (effect.log < spawn_log_.size() && contact_samples_.size() < 8192
        && (spawn_log_[effect.log].key.starts_with("damage_hit:") || spawn_log_[effect.log].key.starts_with("shield_hit:")
            || spawn_log_[effect.log].key.starts_with("asteroid:") || spawn_log_[effect.log].key.starts_with("asteroid_shield_hit:"))) {
        contact_samples_.push_back({samples_, effect.handle, spawn_log_[effect.log].key, effect.age, effect.contact,
            effect.frame, advanced.has_bounds, scale(add(advanced.bounds_min, advanced.bounds_max), 0.5F), effect.detached});
    }
    if (should_detach(effect.age, effect.lifetime, effect.detached)) {
        // The particle object's lifetime ends: FoC detaches its system, which drains.
        auto detached = registry_->detach(effect.handle);
        effect.detached = true;
        effect.drain_from = effect.age;
        gone = !detached || detached.value() == particles::EffectDetachState::released;
    } else if (effect.detached && (advanced.finished || effect.age - effect.drain_from >= drain_limit_frames)) {
        static_cast<void>(registry_->release(effect.handle));
        gone = true;
    }
}

bool BattleEffects::follow_contacts(const tactical::TacticalSnapshot& latest) {
    for (auto effect = effects_.begin(); effect != effects_.end();) {
        if (!effect->contact || effect->detached) { ++effect; continue; }
        auto& contact = *effect->contact;
        const auto owner = space::find_instance(latest, contact.owner);
        auto posed = owner && contact_bones_ ? contact_bones_(contact.owner, contact.bone) : std::nullopt;
        if (!contact.clone_bone.empty() && clone_bones_)
            if (const auto clone = clone_bones_(contact.owner, contact.clone_bone)) posed = clone->bone;
        if (!posed) {
            // PS-04: removal freezes the final frame and obeys the group's leave-particles flag.
            auto detached = registry_->detach(effect->handle);
            effect->detached = true;
            effect->drain_from = effect->age;
            ++contact_removed_;
            if (!detached || detached.value() == particles::EffectDetachState::released) {
                effect = effects_.erase(effect);
                continue;
            }
        } else {
            const auto frame = effect->steps
                ? particles::contact_world_frame(live::effect_frame(posed->frame,
                      live::effect_step(*effect->steps, due_ > effect->born ? due_ - effect->born : 0U).scale), effect->in_model)
                : particles::contact_world_frame(posed->frame, contact.offset);
            if (posed->visible && contact.hidden) {
                // PS-03: showing the same bone resets its group; the particle object's timer continues.
                const ParticleType* type = particle_type(effect->particle);
                auto reset = type && type->system ? registry_->spawn_authored(type->system, seed_++, type->surface_at(frame))
                    : particles::EffectRegistry::Admission{0, particles::EffectRegistry::Refusal::definition_failure};
                if (reset) {
                    if (!registry_->set_frame(reset.handle, frame)) {
                        static_cast<void>(registry_->release(reset.handle));
                        failure_ = "battle contact reset frame could not be placed";
                        return false;
                    }
                    static_cast<void>(registry_->release(effect->handle));
                    effect->handle = reset.handle;
                    contact.hidden = false;
                } else {
                    // The old roots remain stopped. Keep the group hidden so a
                    // later visible sample can retry without claiming a reset.
                    ++effects_dropped_;
                    try {
                        if (refused_effects_.size() < spawn_log_limit)
                            refused_effects_.push_back({samples_, effect->born, effect->lifetime, "contact_reset:" + effect->particle,
                                reset.refusal, reset.requested_bytes, reset.admitted_bytes});
                    } catch (const std::bad_alloc&) { /* The group stays hidden and the counter retains the refusal. */ }
                }
            }
            if (!registry_->set_frame(effect->handle, frame)) {
                failure_ = "battle contact frame could not be placed";
                return false;
            }
            if (effect->surface_offset) {
                const auto place = particles::contact_world_frame(frame, *effect->surface_offset);
                if (!registry_->set_mesh_frame(effect->handle, {place.origin, place.basis})) {
                    failure_ = "battle contact mesh could not be placed";
                    return false;
                }
            }
            contact.last = frame;
            effect->frame = frame;
            if (!posed->visible && !contact.hidden) {
                // PS-03: hidden bones stop births while the existing particles continue to drain.
                if (!registry_->stop_emission(effect->handle)) return false;
                contact.hidden = true;
                ++contact_hidden_;
            }
        }
        ++effect;
    }
    return true;
}

bool BattleEffects::advance_until(const std::uint64_t target) {
    // Ordinary frames retain their exact sample path. A stalled frame folds all
    // elapsed time into at most two worker batches per effect: live, then drain.
    if (particles::EffectRegistry::catchup_folding_default() && target > samples_ && target - samples_ > 2) {
        std::vector<float> deltas;
        std::vector<std::uint32_t> elapsed;
        std::map<particles::EffectHandle, std::size_t> final_particles;
        for (unsigned phase = 0; phase < 2; ++phase) {
            batch_handles_.clear();
            deltas.clear();
            elapsed.clear();
            for (const auto& effect : effects_) {
                const auto start = std::max(samples_, effect.born);
                const auto consumed = static_cast<std::uint64_t>(effect.age);
                const auto wanted = target > effect.born ? target - effect.born : 0U;
                if (start >= target || consumed >= wanted) continue;
                const auto room = std::numeric_limits<std::uint32_t>::max() - effect.age;
                auto count = std::min<std::uint64_t>(wanted - consumed, room);
                if (!effect.detached) count = std::min<std::uint64_t>(count,
                    effect.lifetime > effect.age ? effect.lifetime - effect.age : 1U);
                if (count == 0) continue;

                batch_handles_.push_back(effect.handle);
                elapsed.push_back(static_cast<std::uint32_t>(count));
                deltas.push_back(static_cast<float>(count) * particles::step_clock::seconds_per_frame);
            }
            if (auto advanced = registry_->advance_all(batch_handles_, deltas, camera_frame_, batch_stats_); !advanced) {
                failure_ = "folded effect: " + core::format_diagnostic(advanced.error());
                return false;
            }
            std::size_t next = 0;
            particles_ = 0;
            auto kept = effects_.begin();
            for (auto effect = effects_.begin(); effect != effects_.end(); ++effect) {
                bool gone = false;
                if (next != batch_handles_.size() && batch_handles_[next] == effect->handle) {
                    final_particles[effect->handle] = batch_stats_[next].particles;
                    after_step(*effect, batch_stats_[next], gone, elapsed[next]);
                    ++next;
                }
                if (!gone) {
                    if (kept != effect) *kept = std::move(*effect);
                    ++kept;
                }
            }
            effects_.erase(kept, effects_.end());
        }
        particles_ = 0;
        for (const auto& effect : effects_) particles_ += final_particles[effect.handle];
        samples_ = target;
        return true;
    }
    for (; samples_ < target; ++samples_) {
        particles_ = 0;
        // #638: the effects born by this sample step in one batch on the particle workers; each
        // then ages, detaches or goes in effect order, as one advance after another did.
        batch_handles_.clear();
        for (const LiveEffect& effect : effects_) {
            if (effect.born <= samples_) batch_handles_.push_back(effect.handle);
        }
        if (auto advanced = registry_->advance_all(batch_handles_, particles::step_clock::seconds_per_frame, camera_frame_, batch_stats_);
            !advanced) {
            failure_ = "battle effect: " + core::format_diagnostic(advanced.error());
            return false;
        }
        std::size_t next = 0;
        // Preserve the order of after_step and all survivors. Move the tail only once
        // when a burst of particles drains together, just as on the folded path above.
        auto kept = effects_.begin();
        for (auto effect = effects_.begin(); effect != effects_.end(); ++effect) {
            bool gone = false;
            if (effect->born <= samples_) after_step(*effect, batch_stats_[next++], gone);
            if (gone) continue;
            if (kept != effect) *kept = std::move(*effect);
            ++kept;
        }
        effects_.erase(kept, effects_.end());
    }
    return true;
}

template <typename SampleOf>
bool BattleEffects::update_corrupt_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const double presented_tick, SampleOf& sample_of) {
    // WHE-33/34: one following recipient effect, refreshed in place and removed with its status.
    for (auto effect = effects_.begin(); effect != effects_.end();) {
        if (effect->corrupt_target == sim::invalid_entity_id || effect->detached) { ++effect; continue; }
        const auto* instance = space::find_instance(latest, effect->corrupt_target);
        const auto shown = units(effect->corrupt_target);
        if (!instance || !instance->corrupt || !shown) {
            const auto detached = registry_->detach(effect->handle);
            effect->detached = true;
            effect->drain_from = effect->age;
            if (!detached || detached.value() == particles::EffectDetachState::released) {
                effect = effects_.erase(effect);
                continue;
            }
        } else {
            effect->frame.origin = {static_cast<float>(shown->position[0]), static_cast<float>(shown->position[1]),
                static_cast<float>(shown->position[2])};
            if (!registry_->set_frame(effect->handle, effect->frame)) return false;
        }
        ++effect;
    }
    for (const auto& instance : latest.instances()) {
        if (!instance.corrupt || std::any_of(effects_.begin(), effects_.end(), [&](const auto& effect) {
                return effect.corrupt_target == instance.entity_id && !effect.detached;
            })) continue;
        const auto shown = units(instance.entity_id);
        const auto type = types_.find(instance.corrupt->source_type);
        if (!shown || type == types_.end() || type->second.corrupt_target_particle.empty()) continue;
        birth_ = sample_of(presented_tick);
        const auto before = effects_.size();
        if (!process_spawn(type->second.corrupt_target_particle, shown->position, {}, "corrupt_recipient", latest.completed_tick())) return false;
        if (effects_.size() > before) {
            effects_.back().corrupt_target = instance.entity_id;
            effects_.back().lifetime = std::numeric_limits<std::uint32_t>::max();
        }
    }
    return true;
}

bool BattleEffects::update_concentrate_effects(const tactical::TacticalSnapshot& latest, const UnitLookup& units) {
    for (auto effect = effects_.begin(); effect != effects_.end();) {
        if (effect->concentrate_owner == sim::invalid_entity_id || effect->detached) { ++effect; continue; }
        const auto* owner = space::find_instance(latest, effect->concentrate_owner);
        const bool active = owner && std::any_of(owner->abilities.begin(), owner->abilities.end(), [&](const auto& ability) {
            return ability.kind == tactical::AbilityKind::concentrate_fire && ability.active
                && ability.target == effect->concentrate_target;
        });
        const auto target = units(effect->concentrate_target);
        if (!active || !target) {
            const auto detached = registry_->detach(effect->handle);
            effect->detached = true;
            effect->drain_from = effect->age;
            if (!detached || detached.value() == particles::EffectDetachState::released) {
                effect = effects_.erase(effect);
                continue;
            }
        } else {
            effect->frame.origin = {static_cast<float>(target->position[0]), static_cast<float>(target->position[1]),
                static_cast<float>(target->position[2])};
            if (!registry_->set_frame(effect->handle, effect->frame)) return false;
        }
        ++effect;
    }
    return true;
}

template <typename SampleOf>
bool BattleEffects::update_lure_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const double presented_tick, SampleOf& sample_of) {
    // WLU-09: one effect per luring team at its formation centre (the mean of its shown craft),
    // while a craft's LURE is on; it follows the team and drains when the ability ends.
    // Still retire previously active team effects on the first frame with no lures.
    const bool any_lure = std::any_of(latest.instances().begin(), latest.instances().end(), [](const auto& instance) {
        return std::any_of(instance.abilities.begin(), instance.abilities.end(), [](const auto& ability) {
            return ability.kind == tactical::AbilityKind::lure && ability.active;
        });
    });
    const auto lure_of = [&](const tactical::Squadron& team) -> std::optional<std::pair<std::array<double, 3>, const std::string*>> {
        std::array<double, 3> sum{};
        std::size_t shown_count = 0;
        const std::string* particle = nullptr;
        for (const auto member : team.members) {
            const auto* instance = space::find_instance(latest, member);
            if (!instance) continue;
            const bool luring = std::any_of(instance->abilities.begin(), instance->abilities.end(), [](const auto& ability) {
                return ability.kind == tactical::AbilityKind::lure && ability.active;
            });
            const auto type = types_.find(instance->type_id);
            if (luring && particle == nullptr && type != types_.end() && !type->second.lure_particle.empty())
                particle = &type->second.lure_particle;
            if (const auto shown = units(member)) {
                for (std::size_t axis = 0; axis < 3; ++axis) sum[axis] += shown->position[axis];
                ++shown_count;
            }
        }
        if (particle == nullptr || shown_count == 0) return std::nullopt;
        for (auto& value : sum) value /= static_cast<double>(shown_count);
        return std::pair{sum, particle};
    };
    for (auto effect = effects_.begin(); effect != effects_.end();) {
        if (effect->lure_team == sim::invalid_entity_id || effect->detached) { ++effect; continue; }
        const auto team = std::find_if(latest.squadrons().begin(), latest.squadrons().end(),
            [&](const auto& row) { return row.container == effect->lure_team; });
        const auto centre = any_lure && team != latest.squadrons().end() ? lure_of(*team) : std::nullopt;
        if (!centre) {
            const auto detached = registry_->detach(effect->handle);
            effect->detached = true;
            effect->drain_from = effect->age;
            if (!detached || detached.value() == particles::EffectDetachState::released) {
                effect = effects_.erase(effect);
                continue;
            }
        } else {
            effect->frame.origin = {static_cast<float>(centre->first[0]), static_cast<float>(centre->first[1]),
                static_cast<float>(centre->first[2])};
            if (!registry_->set_frame(effect->handle, effect->frame)) return false;
        }
        ++effect;
    }
    if (!any_lure) return true;
    for (const auto& team : latest.squadrons()) {
        if (std::any_of(effects_.begin(), effects_.end(), [&](const auto& effect) {
                return effect.lure_team == team.container && !effect.detached;
            })) continue;
        const auto centre = lure_of(team);
        if (!centre) continue;
        birth_ = sample_of(presented_tick);
        const auto before = effects_.size();
        if (!process_spawn(*centre->second, centre->first, {}, "lure", latest.completed_tick())) return false;
        if (effects_.size() > before) {
            effects_.back().lure_team = team.container;
            effects_.back().lifetime = std::numeric_limits<std::uint32_t>::max();
        }
    }
    return true;
}

template <typename SampleOf>
bool BattleEffects::update_charged_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const double presented_tick, SampleOf& sample_of) {
    // WHE-36/FD-55: authored charge/charged effects follow the owner and drain at the next
    // admitted cleanup poll. Empty stock fields intentionally produce no substitute particle.
    std::unordered_map<sim::EntityId, bool> blast_phases;
    for (const auto& instance : latest.instances()) {
        for (const auto& ability : instance.abilities) if (ability.kind == tactical::AbilityKind::blast) {
            if (ability.blast_charge_remaining != 0) { blast_phases.emplace(instance.entity_id, false); break; }
            if (ability.blast_charged_presentation) { blast_phases.emplace(instance.entity_id, true); break; }
        }
    }
    const auto blast_phase = [&](const sim::EntityId owner) -> std::optional<bool> {
        const auto found = blast_phases.find(owner);
        return found == blast_phases.end() ? std::nullopt : std::optional<bool>{found->second};
    };
    for (auto effect = effects_.begin(); effect != effects_.end();) {
        if (effect->blast_owner == sim::invalid_entity_id || effect->detached) { ++effect; continue; }
        const auto phase = blast_phase(effect->blast_owner);
        const auto shown = units(effect->blast_owner);
        if (!phase || *phase != effect->blast_charged || !shown) {
            const auto detached = registry_->detach(effect->handle);
            effect->detached = true; effect->drain_from = effect->age;
            if (!detached || detached.value() == particles::EffectDetachState::released) {
                effect = effects_.erase(effect); continue;
            }
        } else {
            effect->frame.origin = {static_cast<float>(shown->position[0]), static_cast<float>(shown->position[1]),
                static_cast<float>(shown->position[2])};
            if (!registry_->set_frame(effect->handle, effect->frame)) return false;
        }
        ++effect;
    }
    if (blast_phases.empty()) return true;
    for (const auto& instance : latest.instances()) {
        const auto phase = blast_phase(instance.entity_id);
        if (!phase) continue;
        const auto shown = units(instance.entity_id);
        const auto type = types_.find(instance.type_id);
        if (!shown || type == types_.end()) continue;
        const auto& particle = *phase ? type->second.blast_charged_particle : type->second.blast_charging_particle;
        if (particle.empty() || std::any_of(effects_.begin(), effects_.end(), [&](const auto& effect) {
            return effect.blast_owner == instance.entity_id && !effect.detached;
        })) continue;
        birth_ = sample_of(presented_tick);
        const auto before = effects_.size();
        if (!process_spawn(particle, shown->position, {}, *phase ? "blast_charged" : "blast_charging", latest.completed_tick())) return false;
        if (effects_.size() > before) {
            effects_.back().blast_owner = instance.entity_id; effects_.back().blast_charged = *phase;
            effects_.back().lifetime = std::numeric_limits<std::uint32_t>::max();
        }
    }
    return true;
}

template <typename SampleOf>
bool BattleEffects::update_jamming_effects(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units, const double presented_tick, SampleOf& sample_of) {
    // WJM-02/ABG-16: the authored owner particle is attached at activation, follows its owner, and goes at termination.
    const auto wanted = latest.jammers();
    if (wanted.empty() && !had_jammers_) return true;
    had_jammers_ = !wanted.empty();
    // FW-32, PS-40. A unit frame alone can survive the model becoming hidden.
    const auto visible_root = [&](const sim::EntityId entity) -> std::optional<particles::EmitterFrame> {
        const auto* instance = space::find_instance(latest, entity);
        const auto type = instance ? types_.find(instance->type_id) : types_.end();
        if (type == types_.end() || !contact_bones_) return std::nullopt;
        const auto root = contact_bones_(entity, type->second.root_bone);
        if (!root || !root->visible) return std::nullopt;
        return root->frame;
    };
    const auto frame_of = [&](const sim::EntityId owner) -> std::optional<particles::EmitterFrame> {
        std::optional<particles::EmitterFrame> ship;
        const auto shown = [&](const sim::EntityId entity) -> std::optional<std::array<double, 3>> {
            const auto root = visible_root(entity);
            if (!root) return std::nullopt;
            if (entity == owner) ship = *root;
            const auto unit = units(entity);
            return unit ? std::optional{unit->position} : std::nullopt;
        };
        const auto at = live::jamming_position(owner, latest.squadrons(), shown);
        if (!at) return std::nullopt;
        if (ship) return ship;
        particles::EmitterFrame frame;
        frame.origin = {static_cast<float>((*at)[0]), static_cast<float>((*at)[1]), static_cast<float>((*at)[2])};
        return frame;
    };
    for (auto effect = effects_.begin(); effect != effects_.end();) {
        if (!effect->jamming || effect->detached) { ++effect; continue; }
        const bool on = std::find(wanted.begin(), wanted.end(), *effect->jamming) != wanted.end();
        const auto frame = on ? frame_of(effect->jamming->owner) : std::nullopt;
        if (!frame) {
            // A draining group would disclose the last position and overlap a new group on return.
            static_cast<void>(registry_->release(effect->handle));
            effect = effects_.erase(effect);
            continue;
        } else {
            effect->frame = *frame;
            if (!registry_->set_frame(effect->handle, effect->frame)) return false;
        }
        ++effect;
    }
    for (const auto& jammer : wanted) {
        const auto& particle = jammer.particle;
        if (particle.empty() || std::any_of(effects_.begin(), effects_.end(), [&](const auto& effect) {
            return effect.jamming == jammer && !effect.detached;
        })) continue;
        const auto frame = frame_of(jammer.owner);
        if (!frame) continue;
        birth_ = sample_of(presented_tick);
        const auto before = effects_.size();
        if (!process_spawn(particle, {frame->origin.x, frame->origin.y, frame->origin.z}, frame->basis, "sensor_jamming",
            latest.completed_tick())) return false;
        if (effects_.size() > before) {
            effects_.back().jamming = jammer;
            effects_.back().lifetime = std::numeric_limits<std::uint32_t>::max();
        }
    }
    return true;
}

void BattleEffects::remember_effect_units(const sim::tactical::TacticalSnapshot& latest, const UnitLookup& units) {
    // Where each unit stood the last frame the local player saw it; one that is in the session
    // but hidden now is forgotten, so what stays for a unit that left is its last visible frame.
    for (const tactical::TacticalInstance& instance : latest.instances()) {
        if (const auto unit = units(instance.entity_id)) last_seen_[instance.entity_id] = *unit;
        else last_seen_.erase(instance.entity_id);
    }
    // #447: a killed craft spinning away is followed the same way until its spin ends.
    for (const tactical::SpinningCraft& craft : latest.spinning()) {
        if (const auto unit = units(craft.entity_id)) last_seen_[craft.entity_id] = *unit;
        else last_seen_.erase(craft.entity_id);
    }
}

template <typename SnapshotFor>
bool BattleEffects::present_combat_effects(const platform::LiveTickEvents& record, const BoneLookup& bones, const FixedCamera& camera, SnapshotFor& snapshot_for) {
    // WSH-12: one owner effect per successful source/handler pulse, even with several recipients.
    // This set visits only this tick's published heal events, never the world or active effects.
    std::set<std::pair<sim::EntityId, std::uint32_t>> healing_owners;
    for (const tactical::CombatEvent& event : record.combat_events) {
        const FighterEffectScope fighter_scope(
            event.kind == tactical::CombatEventKind::projectile_hit || event.kind == tactical::CombatEventKind::heal_pulse
                || event.kind == tactical::CombatEventKind::combat_modifier_applied
                ? event.target : sim::EntityId{});
        if (measure_owner_) {
            ++owner_counts_[0];
            if (event.kind == tactical::CombatEventKind::projectile_hit) ++owner_counts_[1];
        }
        if (event.kind == tactical::CombatEventKind::heal_pulse) {
            const auto source = last_seen_.find(event.shooter);
            if (source == last_seen_.end()) continue;
            const auto source_type = types_.find(source->second.type);
            if (source_type == types_.end() || event.weapon >= source_type->second.healing.size()) continue;
            const auto& handler = source_type->second.healing[event.weapon];
            const auto source_bone = source_type->second.healing_owner_bones[event.weapon];
            const auto lower_bone = [](std::string text) { for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return text; };
            if (!handler.heal_owner_particle.empty() && healing_owners.emplace(event.shooter, event.weapon).second) {
                const FighterEffectScope owner_scope(event.shooter);
                auto owner_point = source->second.position;
                particles::Basis3 owner_basis{};
                if (bones) if (const auto pose = bones(event.shooter, source_bone)) {
                    owner_point = {pose->frame.origin.x, pose->frame.origin.y, pose->frame.origin.z};
                    owner_basis = pose->frame.basis;
                }
                if (!process_spawn(handler.heal_owner_particle, owner_point, owner_basis, "heal_owner", record.tick,
                    event.shooter, source_bone)) return false;
            }
            const auto target = last_seen_.find(event.target);
            if (target == last_seen_.end()) continue;
            const auto target_type = types_.find(target->second.type);
            if (target_type == types_.end()) continue;
            const auto bone_key = std::make_tuple(source->second.type, event.weapon, target->second.type);
            auto chosen_bone = heal_target_bones_.find(bone_key);
            if (chosen_bone == heal_target_bones_.end()) {
                // ABG-08/19: the first authored name present on the recipient model, else its ROOT; chosen once per pair.
                auto resolved = target_type->second.root_bone;
                for (const auto& name : handler.heal_target_bones) {
                    const auto bone = target_type->second.named_bones.find(lower_bone(name));
                    if (bone != target_type->second.named_bones.end()) { resolved = bone->second; break; }
                }
                chosen_bone = heal_target_bones_.emplace(bone_key, resolved).first;
            }
            const std::uint32_t target_bone = chosen_bone->second;
            auto point = target->second.position;
            particles::Basis3 basis{};
            if (bones) if (const auto pose = bones(event.target, target_bone)) {
                point = {pose->frame.origin.x, pose->frame.origin.y, pose->frame.origin.z}; basis = pose->frame.basis;
            }
            bool created = false;
            if (!process_spawn(handler.heal_particle, point, basis, "heal_target", record.tick, event.target, target_bone, &created)) return false;
            ++healing_pulses_; if (created) ++healing_particles_;
            // WSH-08: automatic healing presents the two local effects. Lighting_Effect_Name
            // on this handler does not connect the ships, even when it names a valid effect.
            continue;
        }
        if (event.kind == tactical::CombatEventKind::combat_modifier_applied) {
            // A handed-out combat modifier: the status particle goes on the recipient at the detonation, on its
            // root bone (the original's status-particle bone list is not walked yet).
            const auto particle = combat_mod_particles_.find(event.outcome);
            const auto target = last_seen_.find(event.target);
            if (particle == combat_mod_particles_.end() || target == last_seen_.end()) continue;
            const auto target_type = types_.find(target->second.type);
            if (target_type == types_.end()) continue;
            const std::uint32_t target_bone = target_type->second.root_bone;
            auto point = target->second.position;
            particles::Basis3 basis{};
            if (bones) if (const auto pose = bones(event.target, target_bone)) {
                point = {pose->frame.origin.x, pose->frame.origin.y, pose->frame.origin.z}; basis = pose->frame.basis;
            }
            if (!process_spawn(particle->second, point, basis, "combat_mod_status", record.tick, event.target, target_bone)) return false;
            continue;
        }
        if (event.kind == tactical::CombatEventKind::point_defence_zap) {
            // WLD-12: the beam is drawn while the local player sees the Crusader; the shot's own
            // detonation arrives as its projectile_expired event.
            const auto shooter = entity_types_.find(event.shooter);
            if (shooter != entity_types_.end() && last_seen_.contains(event.shooter)) {
                defence_zaps_.push_back({event.shooter, shooter->second, event.tick,
                    {to_float(event.aim.x), to_float(event.aim.y), to_float(event.aim.z)}});
            }
            continue;
        }
        if (event.kind == tactical::CombatEventKind::projectile_expired) {
            // WAD-07: retain the terminal event even after snapshot history is gone.
            // Its projectile ID selects ability/barrage looks remembered at launch.
            tactical::Projectile projectile;
            projectile.id = event.target;
            projectile.shooter = event.shooter;
            projectile.weapon = event.weapon;
            const auto visibility = projectile_visibility_.find(event.target);
            const auto* look = visibility != projectile_visibility_.end() ? visibility->second.look : look_of(projectile);
            if (look == nullptr) {
                ++spawn_failed_["lifetime_detonation:<unknown weapon>"];
                continue;
            }
            const V position = vec(event.aim);
            // WPJ-31, LBS-05: a dome takes the shot's object detonation at the crossing.
            // Neither surface contact creates a second particle for lifetime expiry.
            const auto route = live::terminal_particle(event);
            const bool ground = route == live::TerminalParticle::ground;
            const bool dome = route == live::TerminalParticle::base_shield;
            const std::string& terminal_name = ground ? look->ground_detonation
                : dome ? look->detonation : look->lifetime_detonation;
            if ((ground || dome) && terminal_name.empty()) continue;
            const auto* terminal = particle_type(terminal_name);
            if (terminal && terminal->decoration) {
                const std::string_view culled = visibility == projectile_visibility_.end() ? "unobserved"
                    : !visibility->second.hide.drawn() ? "hidden"
                    : !projectile_terminal_admitted(event) ? "fog"
                    : !terminal_in_frustum(position, camera) ? "frustum" : "";
                if (!culled.empty()) {
                    ++terminal_culls_[std::string(culled)];
                    continue;
                }
            }
            bool created = false;
            if (!process_spawn(terminal_name, {position.x, position.y, position.z}, {},
                ground ? "ground_detonation" : dome ? "detonation" : "lifetime_detonation",
                record.tick, sim::invalid_entity_id, 0, &created)) return false;
            // WPJ-35/37: successful service is not proof that a particle was created.
            // BA-L-01: even a non-decoration can only sound on land when the
            // projectile observer admitted the terminal through local fog.
            if (!land_muzzle_lookup_ || projectile_terminal_admitted(event)) {
                if (created) terminal_sounds_.push_back({look->projectile, {position.x, position.y, position.z},
                    (event.weapon & 0xc0000000U) == tactical::death_projectile_slot_flag});
            }
            continue;
        }
        if (event.kind != tactical::CombatEventKind::projectile_hit) continue;
        // WRB-12: a shot a Redirect_Blaster handler deflected leaves no impact; its block sound plays instead.
        if ((event.outcome & tactical::hit_outcome_redirected) != 0U) continue;
        // Shown when the local player sees the target: a lethal hit's target has left the
        // session by that tick, and its last visible frame stands for it (#370 review 1).
        const auto* seen_target = last_seen_.find(event.target);
        if (!seen_target) continue;
        ++hit_events_[record.tick];
        const auto shooter = entity_types_.find(event.shooter);
        const ProjectileLook* found = nullptr;
        bool retained_profile = false;
        // #862 (AB-66): an ability shot's hit shows the ability shot's own particles.
        std::optional<std::uint64_t> hit;
        // A combat event names its pre-step snapshot, while record.tick
        // names the completed tick. Reuse this match for the hit-particle pick.
        if (const auto* before = snapshot_for(event.tick)) {
            hit = live::hit_projectile(before->projectiles(), event);
            if (hit) for (const auto& projectile : before->projectiles()) {
                // WRB-08: terminal particles retain the launcher's type, slot and override after reflection.
                if (projectile.id == *hit) {
                    found = look_of(projectile);
                    retained_profile = found != nullptr;
                    break;
                }
            }
        }
        const bool ability = hit && ability_projectiles_.contains(*hit);
        const bool barrage = hit && barrage_projectiles_.contains(*hit);
        if (!retained_profile && shooter != entity_types_.end()) {
            if (const auto type = types_.find(shooter->second); type != types_.end()) {
                const auto& weapons = ability && type->second.ability_weapons.contains(event.weapon)
                    ? type->second.ability_weapons
                    : barrage && type->second.barrage_weapons.contains(event.weapon)
                        ? type->second.barrage_weapons : type->second.weapons;
                if (const auto weapon = weapons.find(event.weapon); weapon != weapons.end()) {
                    found = &weapon->second;
                }
            }
        }
        if (found == nullptr) {
            ++spawn_failed_["hit:<unknown weapon>"];
            continue;
        }
        const ProjectileLook& look = *found;
        const V contact = vec(event.aim);
        const std::array<double, 3> at{contact.x, contact.y, contact.z};
        if ((event.outcome & tactical::hit_outcome_shield_absorbed) != 0U) {
            // BP-17 to BP-19: where the projectile's flight, cast from its frame-step start,
            // first meets the target's collision meshes (its SHIELD mesh among them), facing
            // back along the flight (DEV-58; the original takes the SHIELD mesh's normal).
            const V flight = sub(contact, vec(event.origin));
            std::array<double, 3> place = at;
            const UnitFrame& target = seen_target->second;
            const auto target_looks = types_.find(target.type);
            std::optional<space::ShieldSegmentHit> shield_hit;
            const CollisionLook* const target_shape = target_looks != types_.end() ? target_looks->second.collision.get() : nullptr;
            if (target_shape != nullptr && !target_shape->mesh.triangles.empty()) {
                const space::LivePose pose{target.position, target.yaw_degrees, target.roll_degrees,
                                           target_looks->second.scale, target.pitch_degrees};
                FrameTimer owner_cast(measure_owner_ ? &owner_timings_[8] : nullptr, true);
                if (const auto met = space::shield_flight_hit(target_shape->mesh, pose,
                                                              dvec(vec(event.origin)), dvec(flight),
                                                              look.step_length, &shield_casts_)) {
                    shield_hit = met->hit;
                    ++(met->in_step ? shield_in_step_ : shield_ahead_);
                }
            }
            if (shield_hit) place = shield_hit->contact;
            if (target_looks == types_.end() || !target_looks->second.shield_mesh) {
                ++shield_no_mesh_;
            } else if (shield_hit) {
                ++shield_on_mesh_;
            } else {
                ++shield_mesh_missed_;
            }
            const ParticleType* particle = particle_type(look.shield_absorbed);
            const space::Vec3d direction = space::shield_hit_direction(dvec(flight));
            const space::ShieldHitAxes axes = space::shield_hit_axes(direction,
                                                                     particle != nullptr && particle->attached_to_collision);
            if (shield_samples_.size() < shield_sample_limit) {
                shield_samples_.push_back({record.tick, event.target, at, place, direction});
            }
            const particles::Basis3 basis{vec(axes.x), vec(axes.y), vec(axes.z)};
            if (!process_spawn(look.shield_absorbed, place, basis, "shield", record.tick)) return false;
            // BP-20, BP-63: then one of the target type's Shield_Hit_Particles, at the same
            // place and facing.
            if (target_looks != types_.end()) {
                if (const std::string* pick = hit_pick(target_looks->second.shield_hits, live::HitParticleList::shield,
                                                       event, hit);
                    pick != nullptr && !process_spawn(*pick, place, basis, "shield_hit", record.tick, event.target,
                        shield_hit && shield_hit->triangle < target_shape->bones.size()
                            ? target_shape->bones[shield_hit->triangle] : 0U)) {
                    return false;
                }
            }
            continue;
        }
        if (use_reduced_impact(event.outcome, look.armor_reduced)) {
            if (!process_spawn(look.armor_reduced, at, {}, "armor_reduced", record.tick)) return false;
        } else if (!process_spawn(look.detonation, at, {}, "detonation", record.tick)) {
            return false;
        }
        // BP-63: then one of the target type's Damage_Hit_Particles at the contact.
        if (const auto target_looks = types_.find(seen_target->second.type); target_looks != types_.end()) {
            if (const std::string* pick = hit_pick(target_looks->second.damage_hits, live::HitParticleList::damage,
                                                   event, hit);
                pick != nullptr && !process_spawn(*pick, at, {}, "damage_hit", record.tick, event.target,
                    event.target_hardpoint < target_looks->second.hardpoint_contact_bones.size()
                        ? target_looks->second.hardpoint_contact_bones[event.target_hardpoint] : 0U)) {
                return false;
            }
        }
    }
    return true;
}

template <typename SampleOf, typename SnapshotFor>
bool BattleEffects::present_reached_effects(const std::span<const platform::LiveTickEvents> reached, const UnitLookup& units, const BoneLookup& bones, const FixedCamera& camera, const std::uint64_t due, SampleOf& sample_of, SnapshotFor& snapshot_for) {
    // Events fire on the frame that first reaches their tick, oldest tick first; the effects
    // already live are aged up to each tick's birth before its effects are born.
    for (const platform::LiveTickEvents& record : reached) {
        birth_ = sample_of(static_cast<double>(record.tick) - 1.0);
        if (!fold_catchup_ && !advance_until(std::min(birth_, due))) return false;
        // WHE-63: successful refill emits the authored particle on every current team member.
        // A full-team no-op leaves started_tick/recharge unchanged and emits nothing.
        const auto* after_refill = snapshot_for(record.tick);
        if (after_refill) for (const auto& instance : after_refill->instances()) {
            for (const auto& ability : instance.abilities) {
                if (ability.started_tick + 1 != record.tick) continue;
                const bool concentrate = ability.kind == tactical::AbilityKind::concentrate_fire && ability.active;
                const bool corrupt = ability.kind == tactical::AbilityKind::corrupt_systems && ability.position;
                if ((!concentrate && !corrupt) || !units(instance.entity_id)) continue;
                const auto type = types_.find(instance.type_id);
                if (type == types_.end()) continue;
                // WHE-78: an activation flash at the chosen target, once per start. The
                // authored emitters drain normally; the ability's duration does not retrigger it.
                if (concentrate) {
                    const auto target = units(ability.target);
                    const auto before = effects_.size();
                    const auto authored_scale = type->second.concentrate_scale;
                    const particles::Basis3 basis{{authored_scale, 0, 0}, {0, authored_scale, 0}, {0, 0, authored_scale}};
                    if (target && !process_spawn(type->second.concentrate_particle, target->position, basis,
                                         "concentrate_fire", record.tick)) return false;
                    if (effects_.size() > before) {
                        auto& effect = effects_.back();
                        effect.concentrate_owner = instance.entity_id;
                        effect.concentrate_target = ability.target;
                        if (effect.lifetime == 0) effect.lifetime = std::numeric_limits<std::uint32_t>::max();
                    }
                }
                if (!corrupt) continue;
                const auto convert = [](const sim::math::Fixed value) {
                    return static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale);
                };
                const std::array<double, 3> point{convert(ability.position->x), convert(ability.position->y), convert(ability.position->z)};
                if (!process_spawn(type->second.corrupt_owner_particle, point, {}, "corrupt_area", record.tick)) return false;
            }
        }
        if (after_refill) for (const auto& instance : after_refill->instances()) {
            const auto active = std::find_if(instance.abilities.begin(), instance.abilities.end(), [&](const auto& ability) {
                return ability.kind == tactical::AbilityKind::replenish_wingmen && ability.remaining_frames > 0
                    && ability.started_tick + 1 == record.tick;
            });
            if (active == instance.abilities.end()) continue;
            const auto type = types_.find(instance.type_id);
            if (type == types_.end() || type->second.replenish_particle.empty()) continue;
            const auto group = std::find_if(after_refill->squadrons().begin(), after_refill->squadrons().end(), [&](const auto& team) {
                return std::find(team.members.begin(), team.members.end(), instance.entity_id) != team.members.end();
            });
            if (group == after_refill->squadrons().end()) continue;
            for (const auto member : group->members) {
                const auto shown = units(member);
                if (shown && !process_spawn(type->second.replenish_particle, shown->position, {}, "hero_wingmen", record.tick)) return false;
            }
        }
        // WHE-62/BP-70: retain bomb death effects; WAD-07 supplies the weaken fallback.
        const auto* before_spawn = record.tick > 0 ? snapshot_for(record.tick - 1) : nullptr;
        std::erase_if(seen_deaths_, [&](const auto& death) { return death.second + 8 < record.tick; });
        if (before_spawn) for (const auto& spawn_state : before_spawn->ability_spawns()) {
            if (spawn_state.kind == tactical::AbilityKind::cluster_bomb || spawn_state.kind == tactical::AbilityKind::fow_reveal_ping) continue;
            if (!live::ability_spawn_blasted(spawn_state, after_refill, record.tick)) continue;
            // WSD-11: a self-destruct's source has left the world; the blast shows if it was seen dying.
            // WPJ-40: a land bomb's blast shows where its own place is in view, whatever became of its unit.
            if (spawn_state.kind == tactical::AbilityKind::self_destruct ? !seen_deaths_.contains(spawn_state.source)
                : tactical::land_bomb_kind(spawn_state.kind) && projectile_observer_
                    ? !projectile_observer_(spawn_state.owner, spawn_state.position, record.tick, true)
                    : !units(spawn_state.source)) continue;
            const std::array<double, 3> position{to_float(spawn_state.position.x), to_float(spawn_state.position.y), to_float(spawn_state.position.z)};
            if (tactical::land_bomb_kind(spawn_state.kind))
                terminal_sounds_.push_back({{}, {static_cast<float>(position[0]), static_cast<float>(position[1]),
                    static_cast<float>(position[2])}, false, spawn_state.type});
            const auto type = types_.find(spawn_state.type);
            if (type == types_.end()) continue;
            const auto look = type->second.weapons.find(tactical::object_weapon);
            if (look == type->second.weapons.end()) continue;
            if (!process_spawn(look->second.ability_blast, position, {}, "hero_detonation", record.tick)) return false;
        }
        if (!present_combat_effects(record, bones, camera, snapshot_for)) return false;
        for (const tactical::AsteroidImpact& impact : record.asteroid_impacts) {
            const auto seen = last_seen_.find(impact.target);
            if (seen == last_seen_.end()) continue;
            const auto found = types_.find(seen->second.type);
            if (found == types_.end()) continue;
            const auto& look = found->second;
            // WHZ-73: the damage result selects the list; only the shield branch attaches to the victim.
            const bool shield = impact.outcome.shield_absorbed;
            const auto& choices = shield ? look.shield_hits : look.asteroid_hits;
            if (choices.empty()) continue;
            tactical::CombatEvent key;
            key.tick = record.tick;
            key.shooter = impact.hit.source;
            key.target = impact.target;
            key.target_hardpoint = impact.hit.hardpoint;
            const auto seed = live::hit_event_key(key);
            const auto& particle_name = choices[live::hit_particle_pick(seed,
                shield ? live::HitParticleList::shield : live::HitParticleList::damage, choices.size())];
            auto place = seen->second.position;
            space::Vec3d direction{0.0, 0.0, 1.0};
            if (look.asteroid_collision && !look.asteroid_collision->mesh.triangles.empty()) {
                const auto& triangles = look.asteroid_collision->mesh.triangles;
                const auto& triangle = triangles[live::hit_particle_pick(seed ^ 0x31U, live::HitParticleList::damage, triangles.size())];
                const double u = std::sqrt((static_cast<double>(live::hit_particle_pick(seed ^ 0x32U, live::HitParticleList::damage, 65536)) + 0.5) / 65536.0);
                const double v = (static_cast<double>(live::hit_particle_pick(seed ^ 0x33U, live::HitParticleList::damage, 65536)) + 0.5) / 65536.0;
                space::Vec3d point{};
                space::Vec3d ab{}, ac{}, normal{};
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    point[axis] = (1.0 - u) * triangle.a[axis] + u * (1.0 - v) * triangle.b[axis] + u * v * triangle.c[axis];
                    ab[axis] = triangle.b[axis] - triangle.a[axis];
                    ac[axis] = triangle.c[axis] - triangle.a[axis];
                }
                normal = {ab[1] * ac[2] - ab[2] * ac[1], ab[2] * ac[0] - ab[0] * ac[2], ab[0] * ac[1] - ab[1] * ac[0]};
                place = space::live_model_point(point, seen->second.position, seen->second.yaw_degrees, seen->second.roll_degrees, look.scale, seen->second.pitch_degrees);
                const auto rotated = space::live_model_point(normal, {}, seen->second.yaw_degrees, seen->second.roll_degrees, 1.0, seen->second.pitch_degrees);
                const double length = std::sqrt(rotated[0] * rotated[0] + rotated[1] * rotated[1] + rotated[2] * rotated[2]);
                if (length > 0.0) for (std::size_t axis = 0; axis < 3; ++axis) {
                    direction[axis] = rotated[axis] / length;
                    place[axis] += 0.1 * direction[axis];
                }
            }
            const auto* particle = particle_type(particle_name);
            const auto axes = space::shield_hit_axes(direction, shield && particle != nullptr && particle->attached_to_collision);
            if (!process_spawn(particle_name, place, {vec(axes.x), vec(axes.y), vec(axes.z)},
                    shield ? "asteroid_shield_hit" : "asteroid", record.tick, shield ? impact.target : 0U)) return false;
        }
        for (const tactical::Event& event : record.events) {
            const FighterEffectScope fighter_scope(event.unit);
            if (measure_owner_) ++owner_counts_[2];
            if (event.kind != tactical::EventKind::unit_destroyed && event.kind != tactical::EventKind::hardpoint_destroyed
                && event.kind != tactical::EventKind::spin_away_ended) {
                continue;
            }
            const auto seen = last_seen_.find(event.unit);
            if (seen == last_seen_.end()) continue;  // never seen by the local player
            UnitFrame unit = seen->second;
            // BP-15/BP-30: the particle and breakoff share the death event's pose.
            // A hull kill removes the unit from that snapshot, so use the last live
            // snapshot, also for hardpoints hit in the same kill tick (BP-37).
            const bool killed = std::any_of(record.events.begin(), record.events.end(), [&](const tactical::Event& other) {
                return other.kind == tactical::EventKind::unit_destroyed && other.unit == event.unit;
            });
            const auto* event_pose = snapshot_for(killed && record.tick > 0 ? record.tick - 1 : record.tick);
            if (const auto* instance = event_pose ? space::find_instance(*event_pose, event.unit) : nullptr) {
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    unit.position[axis] = static_cast<double>(instance->fixed_transform.rows[axis][3].raw())
                        / static_cast<double>(sim::math::Fixed::scale);
                }
                const auto facing = live::instance_unit_facing(instance->fixed_transform);
                unit.yaw_degrees = facing[0];
                unit.pitch_degrees = facing[1];
                unit.roll_degrees = facing[2];
            }
            const auto type = types_.find(unit.type);
            if (type == types_.end()) continue;
            // BP-14/BP-15: explosions share the drawn hull's banked unit frame.
            const auto death = death_frame(unit.position, unit.yaw_degrees, unit.roll_degrees, unit.pitch_degrees);
            const auto hardpoint_explosion = [&](const std::uint32_t hardpoint, const std::string& reason) {
                if (hardpoint >= type->second.hardpoint_explosions.size()) return true;
                const V local = vec(type->second.hardpoint_points[hardpoint]);
                return process_spawn(type->second.hardpoint_explosions[hardpoint], death.hardpoint(local),
                                     death.basis, reason, record.tick);
            };
            if (event.kind == tactical::EventKind::unit_destroyed) {
                // WCC-71 (BP-37): the kill self-destructs every destroyable hardpoint before the
                // unit's own explosion: a standing one is destroyed, one already destroyed
                // explodes again. The kill tick's snapshot no longer lists the unit.
                const auto* before = record.tick > 0 ? snapshot_for(record.tick - 1) : nullptr;
                for (const space::SelfDestructHardpoint& hardpoint :
                     space::self_destruct_hardpoints(before, event.unit, record.events)) {
                    if (!hardpoint_explosion(hardpoint.hardpoint, "self_destruct")) return false;
                }
            }
            // #447 SP-03, SP-08: a craft that spins away shows its spin-away explosion when it is
            // killed and is followed on; its death explosion comes when the spin ends.
            const bool spins = event.kind == tactical::EventKind::unit_destroyed
                && std::any_of(record.events.begin(), record.events.end(), [&event](const tactical::Event& other) {
                       return other.kind == tactical::EventKind::spin_away_started && other.unit == event.unit;
                   });
            if (spins) {
                if (!process_spawn(type->second.spin_explosion, death.position, death.basis, "spin_away", record.tick)) return false;
                continue;
            }
            if (event.kind == tactical::EventKind::unit_destroyed || event.kind == tactical::EventKind::spin_away_ended) {
                // UA-17: the wreck plays its own type's explosion, at the height that type is aimed at.
                const WreckLook* const wreck = wreck_of(type->second, event, record.tick);
                auto place = death.position;
                if (wreck) place[2] += wreck->height;
                if (!process_spawn(wreck ? wreck->start_explosion : type->second.death_explosion, place, death.basis,
                                   "death", record.tick)) return false;
                if (event.kind == tactical::EventKind::unit_destroyed) seen_deaths_[event.unit] = record.tick;
                last_seen_.erase_slot(seen);
                continue;
            }
            if (!hardpoint_explosion(event.hardpoint, "hardpoint")) return false;
        }
    }
    return true;
}

const BattleEffects::WreckLook* BattleEffects::wreck_of(const TypeLooks& looks, const tactical::Event& event,
                                                        const std::uint64_t death_tick) const {
    const auto key = animation::wreck_effect_key(looks.death_clones, looks.own_wreck,
        tactical::damage_kind_name(event.damage_kind), death_clone_draw_ ? death_clone_draw_(event.unit, death_tick) : 0U);
    // WLAB-70: keep the filtered own-type fallback for a projectile already spawned by the session.
    if (!land_ && key == looks.own_wreck && looks.death_explosion.empty()) return nullptr;
    const auto found = wrecks_.find(key);
    return found == wrecks_.end() ? nullptr : &found->second;
}

bool BattleEffects::frame(const std::span<const platform::LiveTickEvents> reached,
                          const tactical::TacticalSnapshot& previous, const tactical::TacticalSnapshot& latest,
                          const double alpha, const UnitLookup& units, const FixedCamera& camera,
                          const double presented_tick, const SnapshotAt& snapshot_at, const BoneLookup& bones,
                          const FixedCamera* laser_camera) {
    FrameTimer owner_setup(measure_owner_ ? &owner_timings_[0] : nullptr);
    terminal_sounds_.clear();
    healing_presented_tick_ = presented_tick;
    if (released_) return true;
    ++frames_;
    const auto& depth_camera = laser_camera ? *laser_camera : camera;
    effect_clips_ = {depth_camera.near_plane, depth_camera.far_plane};
    contact_bones_ = bones;
    // The clock starts at the first frame, or earlier at the birth of the oldest event that frame
    // reaches: a session that ran ahead of its first frame (#370 re-review 2) still gives each
    // effect its own tick's birth and ages it by the ticks since.
    if (!clock_start_) {
        clock_start_ = presented_tick;
        if (!reached.empty()) {
            clock_start_ = std::min(presented_tick, static_cast<double>(reached.front().tick) - 1.0);
        }
    }
    camera_frame_ = particles::camera_frame_from_render(camera.eye, camera.target, camera.up);
    // The clock sample of presented tick `tick`, rounded up to a whole sample.
    const auto sample_of = [this](const double tick) {
        return static_cast<std::uint64_t>(std::max(0.0, std::ceil(tick - *clock_start_ - 1.0e-9)));
    };
    const auto due = static_cast<std::uint64_t>(std::max(0.0, std::floor(presented_tick - *clock_start_ + 1.0e-9)));
    due_ = due;
    fold_catchup_ = particles::EffectRegistry::catchup_folding_default() && due > samples_ && due - samples_ > 2;
    // Ordinary frames submit immediately, without a frame-end registry scan; two or more samples upload only the last pass.
    const auto frame_uploads = registry_->defer_uploads(particles::EffectRegistry::defers_catchup_uploads(due, samples_));
    note_types(previous, latest);
    owner_setup.finish();
    FrameTimer owner_lookup(measure_owner_ ? &owner_timings_[1] : nullptr);
    remember_effect_units(latest, units);
    owner_lookup.finish();
    FrameTimer owner_abilities(measure_owner_ ? &owner_timings_[2] : nullptr);
    note_ability_shots(reached, latest, snapshot_at);
    if (!update_corrupt_effects(latest, units, presented_tick, sample_of)) return false;
    if (!update_concentrate_effects(latest, units)) return false;
    if (!update_lure_effects(latest, units, presented_tick, sample_of)) return false;
    if (!update_charged_effects(latest, units, presented_tick, sample_of)) return false;
    if (!update_jamming_effects(latest, units, presented_tick, sample_of)) return false;
    owner_abilities.finish();
    {
        FrameTimer contacts(measure_owner_ ? &owner_timings_[3] : nullptr, true);
        if (!follow_contacts(latest)) return false;
    }
    FrameTimer owner_events(measure_owner_ ? &owner_timings_[4] : nullptr);
    // The admitted frame already owns the normal event's pre/post-step pair.
    // Catch-up records retain older successful history reads for this frame.
    space::EventSnapshotCache event_snapshots(previous, latest);
    const auto snapshot_for = [&](const std::uint64_t tick) {
        return snapshot_at ? event_snapshots.get(tick, snapshot_at) : nullptr;
    };
    if (!present_reached_effects(reached, units, bones, camera, due, sample_of, snapshot_for)) return false;
    for (const WreckEnd& end : std::exchange(wreck_ends_, {})) {
        const auto look = wrecks_.find(core::to_lower(end.type));
        if (look == wrecks_.end()) continue;
        // One hard extent ahead of the wreck and one to its left, along its heading.
        const auto heading = space::live_unit_axes(end.yaw_degrees, 0.0, 0.0);
        auto place = end.position;
        for (std::size_t axis = 0; axis < 2; ++axis)
            place[axis] += heading.x[axis] * look->second.extent[0] + heading.y[axis] * look->second.extent[1];
        place[2] += look->second.height;
        birth_ = sample_of(end.presented_tick);
        if (!process_spawn(look->second.end_explosion, place,
                death_frame(end.position, end.yaw_degrees, end.roll_degrees, end.pitch_degrees).basis, "wreck_end",
                static_cast<std::uint64_t>(std::max(0.0, end.presented_tick)) + 1U)) return false;
    }
    owner_events.finish();
    FrameTimer owner_projectiles(measure_owner_ ? &owner_timings_[5] : nullptr);
    if (!draw_projectiles(previous, latest, alpha, units, depth_camera)) return false;
    owner_projectiles.finish();
    {
        FrameTimer contacts(measure_owner_ ? &owner_timings_[3] : nullptr, true);
        if (!follow_contacts(latest)) return false;
    }
    FrameTimer owner_advance(measure_owner_ ? &owner_timings_[6] : nullptr);
    if (!advance_until(due)) return false;
    batch_handles_.clear();
    for (const LiveEffect& effect : effects_) {
        if (effect.contact && !effect.detached) batch_handles_.push_back(effect.handle);
    }
    if (!batch_handles_.empty() && !registry_->present_all(batch_handles_, camera_frame_)) {
        failure_ = "battle contact particles could not be presented";
        return false;
    }
    if (!draw_model_effects(units)) return false;
    owner_advance.finish();
    FrameTimer owner_finish(measure_owner_ ? &owner_timings_[7] : nullptr);
    // What this frame draws: each new effect's age now is the one it is first seen at.
    for (LiveEffect& effect : effects_) {
        if (effect.drawn) continue;
        effect.drawn = true;
        if (effect.log < spawn_log_.size()) spawn_log_[effect.log].first_age = effect.age;
    }
    live::retain_flying_projectiles(projectile_visibility_, presented_flights_.rows());
    return true;
}

} // namespace eawr::presentation::godot_backend
