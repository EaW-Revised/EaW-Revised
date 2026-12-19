#include "eawr/sim/tactical/land_surface_state.hpp"

#include "eawr/sim/tactical/damage.hpp"
#include "eawr/sim/tactical/land_terrain.hpp"
#include "tactical_internal.hpp"

#include <algorithm>
#include <limits>

namespace eawr::sim::tactical {
namespace {

using Stat = LandSurfaceStat;
using Requests = std::vector<LandSurfaceHitRequest>;
using Result = core::Result<Requests>;

// WLEN-32..35. These are TED logical materials, independent of mounted trigger IDs.
enum class Group { other, good, high, speed, hazard, mud };
Group group(std::optional<std::int32_t> material) {
    if (!material) return Group::other;
    switch (*material) {
    case 12: return Group::good;
    case 13: return Group::high;
    case 14: case 4: return Group::speed;
    case 15: case 8: return Group::hazard;
    case 6: return Group::mud;
    default: return Group::other;
    }
}

bool resolved(const LandSurfaceProfile& profile) {
    return profile.trigger_state == LandSurfaceState::authored && profile.trigger
        && profile.definition == LandSurfaceState::authored;
}

bool authored(const LandSurfaceScalar& scalar) {
    return scalar.state == LandSurfaceState::authored && scalar.value.has_value();
}

// Split before scaling as for WAD-17. Both products fit int64 for the full
// nonnegative Q24 domain at the tactical frame rate. LC-20 allows zero frames.
core::Result<std::uint64_t> deadline(std::uint64_t from, math::Fixed delay) {
    using Time = core::Result<std::uint64_t>;
    if (delay.raw() < 0)
        return Time::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
            "negative land surface damage delay"));
    const auto seconds = delay.raw() / math::Fixed::scale;
    const auto fraction = delay.raw() % math::Fixed::scale;
    const auto frames = static_cast<std::uint64_t>(seconds * logical_frames_per_second
        + fraction * logical_frames_per_second / math::Fixed::scale);
    if (frames > std::numeric_limits<std::uint64_t>::max() - from)
        return Time::failure(detail::diagnostic(math::diagnostic_codes::overflow,
            "land surface damage deadline exceeds the gameplay frame range"));
    return Time::success(from + frames);
}

void change_modifiers(std::vector<LandSurfaceModifier>& entries, const LandSurfaceProfile& profile,
    Group old, Group next, std::int32_t material, const LandSurfaceTurn& turn) {
    const auto source = *profile.trigger;
    const auto remove = [&](Stat stat) {
        std::erase_if(entries, [&](const auto& entry) { return entry.trigger == source && entry.stat == stat; });
    };
    const auto add = [&](Stat stat, const LandSurfaceScalar& scalar) {
        if (authored(scalar) && scalar.value->raw() != 0)
            entries.push_back({source, stat, *scalar.value});
    };
    const auto* row = turn.has_combat_data ? profile.row(material).settings : nullptr;

    // LC-16..19. Exit takes precedence over entry within each group. The
    // hazard exit comes last and can erase a speed entry just admitted above it.
    if (old == Group::good) {
        remove(Stat::defense);
        remove(Stat::damage);
    } else if (next == Group::good && row && !turn.converted_to_enemy) {
        add(Stat::defense, row->defense_mod);
        add(Stat::damage, row->damage_mod);
    }
    if (old == Group::high) {
        remove(Stat::reveal_range);
        remove(Stat::fire_range);
    } else if (next == Group::high && row && !turn.converted_to_enemy) {
        add(Stat::reveal_range, row->fow_reveal_range_mod);
        add(Stat::fire_range, row->fire_range_mod);
    }
    if (old == Group::speed) remove(Stat::speed);
    else if (next == Group::speed && row) add(Stat::speed, row->speed_mod);
    if (old == Group::hazard) remove(Stat::speed);
}
} // namespace

Hit LandSurfaceHitRequest::ordinary_hit(const std::uint32_t terrain_damage_type) const noexcept {
    Hit hit;
    hit.amount = amount;
    hit.damage_type = terrain_damage_type;
    return hit;
}

Result service_land_surface(const LandSurfaceBinding& binding, LandSurfaceActor& actor,
    const LandTerrain& terrain, const LandSurfaceTurn& turn) {
    const auto profiles = binding.occurrences();
    if (actor.actor == invalid_entity_id || actor.type != binding.type()
        || (!actor.previous.empty() && actor.previous.size() != profiles.size()))
        return Result::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
            "land surface actor does not match its bound occurrences"));
    if (actor.previous.empty()) {
        actor.previous.resize(profiles.size());
        return Result::success({});
    }
    const auto material = terrain.surface_at(turn.x, turn.y);
    if (!material) return Result::success({}); // no inferred default or transition
    const auto next = group(material);

    // LC-20. Stage the shared clock and requests before publishing any changes.
    // No modifier reduction or delivery occurs here, so both passes observe
    // the same pre-turn materials even if a later deadline fails to advance.
    auto hazard = actor.hazard;
    Requests requests;
    bool changed = false;
    for (std::size_t i = 0; i < profiles.size(); ++i) {
        const auto& profile = profiles[i];
        if (!resolved(profile)) continue;
        if (actor.previous[i] != material) {
            changed = true;
            if (!turn.has_combat_data) continue;
            if (group(actor.previous[i]) == Group::hazard) {
                if (next == Group::other) hazard.reset();
            } else if (next == Group::hazard) {
                const auto* row = profile.row(material).settings;
                if (!row || !authored(row->terrain_damage) || row->terrain_damage.value->raw() <= 0
                    || !authored(row->terrain_damage_delay_seconds)) continue;
                const auto delay = *row->terrain_damage_delay_seconds.value;
                const auto due = deadline(turn.frame, delay);
                if (!due) return Result::failure(due.error());
                hazard = LandSurfaceHazard{*row->terrain_damage.value, delay, due.value()};
            }
        } else if (turn.has_combat_data && next == Group::hazard && hazard
            && hazard->amount.raw() > 0 && hazard->deadline <= turn.frame) {
            // Even a valid occurrence without its own damage row spends the
            // shared deadline once. Late service advances from the old deadline.
            const auto due = deadline(hazard->deadline, hazard->delay_seconds);
            if (!due) return Result::failure(due.error());
            hazard->deadline = due.value();
            requests.push_back({actor.actor, turn.frame, i, hazard->amount});
        }
    }
    if (changed) {
        for (std::size_t i = 0; i < profiles.size(); ++i) {
            if (actor.previous[i] == material || !resolved(profiles[i])) continue;
            change_modifiers(actor.modifiers, profiles[i], group(actor.previous[i]), next, *material, turn);
            actor.previous[i] = material;
        }
    }
    actor.hazard = hazard;
    return Result::success(std::move(requests));
}

} // namespace eawr::sim::tactical
