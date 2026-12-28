#pragma once

#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <cstdint>
#include <optional>

namespace eawr::sim::tactical::session_detail {

// WLAB-66: `toss` is a bomb still in the hand; `deadline` is the frame it is thrown, and it is no blast of its own.
enum class ChargeTrigger : std::uint8_t { timer, proximity, remote, toss };

// Each placement survives independently of the caster's slot and cooldown.
// For an attached charge the point is an offset in world axes.
struct LandCharge {
    PlayerId owner{};
    TypeId type{};
    EntityId host{};
    math::Vec3 point{};
    ChargeTrigger trigger{};
    std::uint64_t placed{}, armed{}, deadline{};
    math::Fixed radius{};
    AbilityKind kind{AbilityKind::untargeted_sticky_bomb};
    EntityId caster{};

    [[nodiscard]] bool winding() const noexcept { return trigger == ChargeTrigger::toss; }

    [[nodiscard]] bool valid(std::uint64_t tick) const noexcept {
        if (!type || placed > tick || armed < placed) return false;
        switch (trigger) {
        case ChargeTrigger::timer: return deadline >= armed && deadline >= tick && radius == math::Fixed{};
        case ChargeTrigger::toss: return caster != invalid_entity_id && deadline == armed && radius == math::Fixed{};
        case ChargeTrigger::proximity: return !deadline && radius > math::Fixed{};
        case ChargeTrigger::remote: return !deadline && radius == math::Fixed{};
        }
        return false;
    }

    // Missing hosts and out-of-bounds sums cannot produce a blast at the origin.
    template <class Locate>
    [[nodiscard]] std::optional<math::Vec3> position(Locate&& locate) const {
        if (host == invalid_entity_id) return point;
        const auto origin = locate(host);
        math::Vec3 result;
        if (!origin || !math::try_add(origin->x, point.x, result.x)
            || !math::try_add(origin->y, point.y, result.y)
            || !math::try_add(origin->z, point.z, result.z)) return std::nullopt;
        return result;
    }

    // The caller supplies eligible candidates from the land spatial index.
    [[nodiscard]] bool in_range(math::Vec3 center, math::Vec3 candidate) const noexcept {
        math::Vec3 delta{};
        return trigger == ChargeTrigger::proximity && radius > math::Fixed{}
            && math::try_subtract(candidate.x, center.x, delta.x)
            && math::try_subtract(candidate.y, center.y, delta.y)
            && math::compare_squared_lengths(delta, {radius, {}, {}}) <= 0;
    }

    template <class Locate, class AnyEligible>
    [[nodiscard]] std::optional<math::Vec3> detonation(std::uint64_t tick,
        std::optional<PlayerId> command, Locate&& locate, AnyEligible&& any_eligible) const {
        if (tick < armed) return std::nullopt;
        switch (trigger) {
        case ChargeTrigger::timer: return tick >= deadline ? position(locate) : std::nullopt;
        case ChargeTrigger::toss: return std::nullopt;
        case ChargeTrigger::remote: return command == owner ? position(locate) : std::nullopt;
        case ChargeTrigger::proximity:
            if (const auto center = position(locate); center && any_eligible(owner, *center, radius,
                    [&](math::Vec3 candidate) { return in_range(*center, candidate); })) return center;
            return std::nullopt;
        }
        return std::nullopt;
    }
    friend bool operator==(const LandCharge&, const LandCharge&) = default;
};

struct LandSummon {
    EntityId caster{}, squad{};
    [[nodiscard]] bool valid(std::uint64_t) const noexcept { return caster && squad && caster != squad; }
    friend bool operator==(const LandSummon&, const LandSummon&) = default;
};

struct LandSpawnClock {
    EntityId caster{};
    std::uint64_t ready{};
    [[nodiscard]] bool valid(std::uint64_t tick) const noexcept { return caster && ready >= tick; }
    friend bool operator==(const LandSpawnClock&, const LandSpawnClock&) = default;
};

// LR11-06: one record per successfully deployed team, released on detachment.
struct LandDeployment {
    EntityId carrier{}, squad{};
    [[nodiscard]] bool valid(std::uint64_t) const noexcept { return carrier && squad && carrier != squad; }
    friend bool operator==(const LandDeployment&, const LandDeployment&) = default;
};

} // namespace eawr::sim::tactical::session_detail
