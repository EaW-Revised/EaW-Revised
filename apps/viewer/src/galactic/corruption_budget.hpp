#pragma once

#include "eawr/presentation/particles/render.hpp"
#include "eawr/presentation/particles/step_clock.hpp"

#include <algorithm>
#include <deque>
#include <vector>

namespace eawr::viewer::galactic {

// PS-42: the particles of the campaign map step by the scene clock too. `elapsed` is in real seconds.
[[nodiscard]] inline float step_seconds(const double elapsed) noexcept {
    return static_cast<float>(std::max(0.0, elapsed) * presentation::particles::step_clock::per_real_second);
}

// WGP-03: elapsed is already filtered by animation_elapsed, including the authored
// animate-during-pause choice. A frozen tick must not age a delayed publication.
[[nodiscard]] inline core::Result<void> catch_up_corruption_effect(
    presentation::particles::EffectRegistry& registry, presentation::particles::EffectHandle handle,
    double logical_age, double elapsed, const presentation::particles::CameraFrame& camera) {
    if (elapsed <= 0.0) return core::Result<void>::success();
    const auto catch_up = std::max(0.0, logical_age - elapsed);
    if (catch_up <= 0.0) return core::Result<void>::success();
    const auto advanced = registry.advance(handle, step_seconds(catch_up), camera);
    if (!advanced) return core::Result<void>::failure(advanced.error());
    return core::Result<void>::success();
}

// GOL-21: a script may attach hundreds of particle objects in one logical frame, and again each time it re-attaches
// them. Creating or ending them all in one rendered frame hitches, so each service does at most this many of either.
inline constexpr std::size_t script_particles_per_service = 32;

// Appends the oldest waiting rows to out, at most limit of them. Rows that have already expired are dropped and do not
// use up the slice: after a HUD reset the retained feed is read again from the start.
template <class Row, class Expired>
void take_spawn_slice(std::deque<Row>& waiting, std::vector<Row>& out, std::size_t limit, Expired expired) {
    while (limit > 0 && !waiting.empty()) {
        if (!expired(waiting.front())) {
            out.push_back(std::move(waiting.front()));
            --limit;
        }
        waiting.pop_front();
    }
}

// Presentation budget per owner (each occupied layer, and the line owner).
// Charge reserved CPU slots, rather than the maximum offered to each effect.
class CorruptionParticleBudget final {
public:
    explicit CorruptionParticleBudget(std::size_t limit = 262144) : limit_(limit) {}
    void begin_frame() { refused_ = 0; }
    [[nodiscard]] core::Result<std::optional<presentation::particles::EffectHandle>> spawn(
        presentation::particles::EffectRegistry& registry,
        const presentation::particles::SystemDefinition& definition, std::uint32_t seed,
        std::size_t requested = 4096, std::optional<presentation::particles::MeshBinding> mesh = std::nullopt) {
        using Result = core::Result<std::optional<presentation::particles::EffectHandle>>;
        const auto capacity = std::min(requested, limit_ - used_);
        if (!capacity) { ++refused_; return Result::success(std::nullopt); }
        auto spawned = mesh ? registry.spawn(definition, seed, capacity, std::move(*mesh))
                            : registry.spawn(definition, seed, capacity);
        if (!spawned) return Result::failure(spawned.error());
        used_ += registry.reserved_particles(spawned.value());
        return Result::success(spawned.value());
    }
    [[nodiscard]] core::Result<void> release(presentation::particles::EffectRegistry& registry,
        presentation::particles::EffectHandle handle) {
        const auto reserved = registry.reserved_particles(handle);
        auto released = registry.release(handle);
        if (released) used_ -= reserved;
        return released;
    }
    [[nodiscard]] std::size_t used() const { return used_; }
    [[nodiscard]] core::Result<presentation::particles::EffectDetachState> detach(
        presentation::particles::EffectRegistry& registry, presentation::particles::EffectHandle handle) {
        const auto reserved = registry.reserved_particles(handle);
        auto detached = registry.detach(handle);
        if (detached && detached.value() == presentation::particles::EffectDetachState::released) used_ -= reserved;
        return detached;
    }
    [[nodiscard]] std::size_t refused() const { return refused_; }
private:
    std::size_t limit_, used_{}, refused_{};
};

} // namespace eawr::viewer::galactic
