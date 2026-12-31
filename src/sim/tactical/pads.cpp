#include "pads_internal.hpp"

#include <algorithm>
#include <limits>

namespace eawr::sim::tactical {
namespace {
template <typename T>
const T* find_type(const std::vector<T>& entries, const TypeId type) noexcept {
    const auto found = std::lower_bound(entries.begin(), entries.end(), type,
        [](const T& entry, const TypeId key) { return entry.type < key; });
    return found != entries.end() && found->type == type ? &*found : nullptr;
}
const Player* player_of(const std::span<const Player> players, const PlayerId id) {
    const auto found = std::lower_bound(players.begin(), players.end(), id,
        [](const Player& entry, const PlayerId key) { return entry.player_id < key; });
    return found != players.end() && found->player_id == id ? &*found : nullptr;
}
bool allied(const std::span<const Player> players, const PlayerId a, const PlayerId b) {
    const auto* left = player_of(players, a);
    const auto* right = player_of(players, b);
    return left != nullptr && right != nullptr && left->team_id == right->team_id;
}
math::Fixed step_of(const math::Fixed seconds) {
    // WHZ-40/45: service cadence 4, logical FPS 30. Zero duration advances immediately.
    if (seconds.raw() <= 0) return math::Fixed::from_raw(math::Fixed::scale);
    // Round positive progress upward by at most one Q24 unit: authored 8/10-second captures
    // reach their expected service instead of slipping four frames on accumulated truncation.
    constexpr auto numerator = std::int64_t{4} * math::Fixed::scale * math::Fixed::scale;
    const auto denominator = seconds.raw() * 30;
    return math::Fixed::from_raw(numerator / denominator + (numerator % denominator != 0 ? 1 : 0));
}
bool influences(const PadRules& rules, const TypeId type) {
    const auto* entry = rules.candidate(type);
    return entry == nullptr || (entry->collidable && entry->influences);
}
}

const CaptureProfile* PadRules::point(const TypeId type) const noexcept { return find_type(capture, type); }

bool capture_time_improves(const CaptureProfile& point, const FactionId faction, const math::Fixed delta,
    const math::Fixed current) {
    if (!point.captures || point.radius.raw() <= 0 || point.transition_seconds.raw() <= 0
        || point.transition_seconds.raw() > std::numeric_limits<std::int64_t>::max() / 30
        || delta.raw() >= 0 || delta.raw() <= -math::Fixed::scale
        || !std::binary_search(point.affiliation.begin(), point.affiliation.end(), faction)) return false;
    const auto next = math::add(current, delta);
    if (!next || current.raw() > 0) return false;
    const auto scaled = [&](const math::Fixed value) {
        return math::multiply(point.transition_seconds,
            math::Fixed::from_raw(math::Fixed::scale + std::max(value, player_modifier_floor).raw()));
    };
    const auto before = scaled(current);
    const auto after = scaled(next.value());
    if (!before || !after) return false;
    const auto services = [](const math::Fixed seconds) {
        return 1 + (math::Fixed::scale - 1) / step_of(seconds).raw();
    };
    return services(after.value()) < services(before.value());
}

const ConstructionProfile* PadRules::child(const TypeId type) const noexcept { return find_type(construction, type); }
const ConstructionProfile* PadRules::product(const TypeId constructed) const noexcept {
    const auto found = std::find_if(construction.begin(), construction.end(),
        [&](const ConstructionProfile& entry) { return entry.constructed == constructed; });
    return found != construction.end() ? &*found : nullptr;
}
const CaptureInfluence* PadRules::candidate(const TypeId type) const noexcept { return find_type(influence, type); }
const PadRules::RespawnProfile* PadRules::replacement(const TypeId type) const noexcept { return find_type(respawn, type); }

core::Result<math::Vec3> pad_attachment_position(const CaptureProfile& profile, const math::Vec3& position,
    const math::Quat& rotation) {
    const auto transform = math::to_matrix(rotation, position);
    if (!transform) return core::Result<math::Vec3>::failure(transform.error());
    return math::transform_point(transform.value(), profile.attachment);
}

std::vector<PadChild> standing_pad_children(const PadRules& rules, const std::span<const UnitState> units) {
    std::vector<PadChild> links;
    std::vector<const UnitState*> products;
    for (const auto& unit : units) if (rules.product(unit.type_id) != nullptr) products.push_back(&unit);
    if (products.empty()) return links;
    for (const auto& pad : units) {
        const auto* profile = rules.point(pad.type_id);
        if (profile == nullptr || !profile->build_pad) continue;
        const auto socket = pad_attachment_position(*profile, pad.position, pad.rotation);
        if (!socket) continue;
        const auto child = std::find_if(products.begin(), products.end(), [&](const UnitState* unit) {
            return unit->entity_id != pad.entity_id && unit->position == socket.value() && unit->rotation == pad.rotation
                && std::none_of(links.begin(), links.end(), [&](const PadChild& link) { return link.child == unit->entity_id; });
        });
        if (child != products.end()) links.push_back({pad.entity_id, (*child)->entity_id});
    }
    std::sort(links.begin(), links.end(), [](const PadChild& a, const PadChild& b) { return a.pad < b.pad; });
    return links;
}

std::optional<RespawnState> respawn_after_death(const UnitState& unit, const PadRules& rules,
    const bool death_clone) noexcept {
    const auto* profile = rules.replacement(unit.type_id);
    if (death_clone || profile == nullptr) return std::nullopt;
    // WHZ-52: only a capture point comes back neutral; a build pad that is none keeps its owner.
    const auto* point = rules.point(unit.type_id);
    const bool neutral = point != nullptr && point->captures;
    return RespawnState{unit.type_id, neutral ? rules.neutral : unit.owner,
        unit.position, unit.rotation, neutral ? SeatId{} : unit.controller_seat};
}

math::Fixed pad_cooldown_progress(const PadState& state, const std::uint64_t frame) noexcept {
    if (state.cooldown_until <= state.cooldown_start || frame >= state.cooldown_until) {
        return math::Fixed::from_raw(math::Fixed::scale);
    }
    if (frame <= state.cooldown_start) return {};
    return math::Fixed::from_raw(static_cast<std::int64_t>((frame - state.cooldown_start)
        * math::Fixed::scale / (state.cooldown_until - state.cooldown_start)));
}

PlayerId service_capture(const CaptureProfile& profile, PadState& state, const PlayerId owner,
    const PlayerId neutral, const std::span<const Player> players,
    const std::span<const CaptureCandidate> candidates, const PadRules& rules,
    const EntityId point, const math::Vec3& position,
    const std::span<const std::pair<PlayerId, math::Fixed>> adjustments) {
    // A pad that is not a capture point keeps its owner (LE-LOADER).
    if (!profile.captures) return owner;
    if (state.under_construction != invalid_entity_id || state.constructed != invalid_entity_id) return owner;
    PlayerId wanted = neutral;
    bool present = false;
    for (const auto& candidate : candidates) {
        const auto& body = candidate.body;
        const auto* player = player_of(players, body.owner);
        if (!candidate.eligible || body.entity_id == point || !influences(rules, candidate.type)
            || player == nullptr
            || !std::binary_search(profile.affiliation.begin(), profile.affiliation.end(), player->faction_id)
            || !within_range(position, body.position, profile.radius, RangeMetric::spatial)) continue;
        if (!present) {
            wanted = owner == neutral ? body.owner : owner;
            present = true;
        }
        if (!allied(players, wanted, body.owner)) {
            wanted = neutral;
            break;
        }
    }
    if (!present && profile.ownership_sticks) wanted = owner;
    return detail::advance_capture(profile, state, owner, wanted, adjustments);
}

PlayerId detail::advance_capture(const CaptureProfile& profile, PadState& state,
    const PlayerId owner, const PlayerId wanted,
    const std::span<const std::pair<PlayerId, math::Fixed>> adjustments) {
    if (wanted == owner) {
        state.progress = math::Fixed::from_raw(std::max<std::int64_t>(0,
            state.progress.raw() - step_of(profile.transition_seconds).raw()));
        if (state.progress.raw() == 0) state.target = owner;
        return owner;
    }
    state.target = wanted;
    // WBR-02: the ledger of the player the point moves toward; one plus its total, and a result that is not
    // positive falls back to one (the ledger's own -0.99 floor makes that unreachable).
    const auto ledger = std::lower_bound(adjustments.begin(), adjustments.end(), wanted,
        [](const auto& row, const PlayerId id) { return row.first < id; });
    auto modifier = math::Fixed::from_raw(math::Fixed::scale
        + (ledger != adjustments.end() && ledger->first == wanted ? ledger->second.raw() : 0));
    if (modifier.raw() <= 0) modifier = math::Fixed::from_raw(math::Fixed::scale);
    const auto seconds = math::multiply(profile.transition_seconds, modifier).value();
    state.progress = math::Fixed::from_raw(std::min(math::Fixed::scale,
        state.progress.raw() + step_of(seconds).raw()));
    if (state.progress.raw() < math::Fixed::scale) return owner;
    state.progress = {};
    return wanted;
}

bool pad_construction_allowed(const CaptureProfile& profile, const PadState& state,
    const PlayerId builder, const std::span<const Player> players,
    const std::span<const CaptureCandidate> candidates, const PadRules& rules,
    const EntityId point, const math::Vec3& position) {
    if (state.under_construction != invalid_entity_id || state.constructed != invalid_entity_id) return false;
    for (const auto& candidate : candidates) {
        const auto* entry = rules.candidate(candidate.type);
        if (!candidate.eligible || candidate.body.entity_id == point || !influences(rules, candidate.type)
            || (entry != nullptr && !entry->blocks_construction) || allied(players, builder, candidate.body.owner)) continue;
        if (strictly_within_range(position, candidate.body.position, profile.radius, RangeMetric::spatial)) return false;
    }
    return true;
}

ConstructionState begin_construction(const EntityId parent, const PlayerId builder,
    const std::uint64_t frame, const std::uint32_t seconds, const math::Fixed maximum) {
    const auto frames = std::uint64_t{seconds} * 30;
    return {parent, builder, frame + frames,
        math::Fixed::from_raw(frames == 0 ? 0 : maximum.raw() / static_cast<std::int64_t>(frames)), frame};
}

math::Fixed service_construction(const math::Fixed hull, const math::Fixed maximum,
    const ConstructionState& state) noexcept {
    return math::Fixed::from_raw(std::min(maximum.raw(), hull.raw() + state.increment.raw()));
}
} // namespace eawr::sim::tactical
