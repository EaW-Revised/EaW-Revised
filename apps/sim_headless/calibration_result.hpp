#pragma once

#include "eawr/sim/tactical/combat.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sim_headless::calibration {

// Keep ownership after removal: a shot can outlive its shooter or kill its target.
struct Contact {
    std::optional<std::uint64_t> first_damage, first_loss, closest_tick;

    void positions(std::uint64_t tick, std::span<const eawr::sim::tactical::UnitState> live) {
        namespace math = eawr::sim::math;
        for (const auto& unit : live) {
            if (!first_damage) owners[unit.entity_id] = unit.owner;
            if (unit.owner != 1) continue;
            for (const auto& other : live) {
                if (other.owner != 2) continue;
                // Tactical coordinates are bounded. Compare exact squares before rounding once.
                const auto& a = unit.position;
                const auto& b = other.position;
                const math::Vec3 delta{math::Fixed::from_raw(a.x.raw() - b.x.raw()),
                    math::Fixed::from_raw(a.y.raw() - b.y.raw()), math::Fixed::from_raw(a.z.raw() - b.z.raw())};
                if (!closest_tick || math::compare_squared_lengths(delta, closest) < 0) {
                    closest_tick = tick;
                    closest = delta;
                }
            }
        }
    }

    void events(std::span<const eawr::sim::tactical::CombatEvent> combat,
                std::span<const eawr::sim::tactical::Event> changes) {
        namespace tac = eawr::sim::tactical;
        // Event indices start at zero. Report completed ticks, like positions and duration.
        if (!first_damage) for (const auto& hit : combat) {
            if (hit.kind != tac::CombatEventKind::projectile_hit || hit.threat_lost.raw() <= 0) continue;
            const auto source = owners.find(hit.shooter), target = owners.find(hit.target);
            if (source == owners.end() || target == owners.end()) continue;
            if ((source->second == 1 && target->second == 2) || (source->second == 2 && target->second == 1)) {
                first_damage = hit.tick + 1;
                break;
            }
        }
        if (!first_loss) for (const auto& change : changes) {
            if (change.kind == tac::EventKind::unit_destroyed && (change.player == 1 || change.player == 2)) {
                first_loss = change.tick + 1;
                break;
            }
        }
    }

    std::optional<std::int64_t> distance_raw() const {
        if (!closest_tick) return std::nullopt;
        return eawr::sim::math::length(closest).value().raw();
    }

    std::string fields() const {
        const auto number = [](auto value) { return value ? std::to_string(*value) : "null"; };
        return ",\"first_damage_tick\":" + number(first_damage) + ",\"first_loss_tick\":" + number(first_loss)
            + ",\"closest_tick\":" + number(closest_tick) + ",\"closest_distance_raw\":" + number(distance_raw());
    }

private:
    std::map<eawr::sim::EntityId, eawr::sim::tactical::PlayerId> owners;
    eawr::sim::math::Vec3 closest{};
};

// One slot per purchased unit. A squadron, including all its craft, occupies one slot.
// Spawned escorts have no slot and cannot keep a defeated roster in the fight.
struct Slot {
    std::uint32_t side;
    std::int64_t cost;
    bool alive;
};

struct Result {
    std::array<std::int64_t, 2> lost{};
    std::array<std::vector<std::size_t>, 2> survivors;
    std::uint32_t winner{}; // zero for time limit or mutual destruction
};

inline Result tally(std::span<const Slot> slots) {
    Result result;
    std::array<std::size_t, 2> next{};
    for (const auto& slot : slots) {
        const auto side = slot.side - 1;
        if (slot.alive) result.survivors.at(side).push_back(next.at(side));
        else result.lost.at(side) += slot.cost;
        ++next.at(side);
    }
    const bool left = !result.survivors[0].empty();
    const bool right = !result.survivors[1].empty();
    if (left != right) result.winner = left ? 1U : 2U;
    return result;
}

} // namespace sim_headless::calibration
