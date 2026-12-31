#pragma once

#include "session_impl.hpp"
#include "motion_internal.hpp"

namespace eawr::sim::tactical::session_detail {

[[nodiscard]] std::string command_context(const CommandKey& key);

// MV-51: a point the squadron flies to is held to `box`'s move bounds.
void apply_squadron_order(SquadronState& state, const CommandPayload& payload, const math::Vec3& position,
    const SquadronTable& table, const MapBox& box = MapBox{});
// FO-03: the squadron flies to where the target of its attack order was last seen. A buzz approach keeps its base
// target as well, but under a move order (FS-23).
[[nodiscard]] inline bool seeks_lost_target(const Order& order, const SquadronState& state) noexcept {
    return state.mode == SquadronMode::move && order.kind == OrderKind::attack && state.formation
        && state.formation->base_target != invalid_entity_id && state.formation->base_target == order.target;
}

[[nodiscard]] const Footprint* tracked_footprint(const MotionTable& table, const TypeId type) noexcept;
// The footprint other units' queries meet: none for a special submit type (AV-24).
[[nodiscard]] const Footprint* held_footprint(const MotionTable& table, const TypeId type) noexcept;

[[nodiscard]] core::Result<std::vector<Prediction>> sample_windows(const MotionState& motion, const std::uint64_t start,
    const std::uint32_t interval, const std::uint32_t windows, const math::Vec3 position, const math::Fixed yaw,
    const std::optional<std::uint64_t> clip = std::nullopt);

[[nodiscard]] core::Result<std::vector<Prediction>> sample_ahead(const MotionState* current, const std::uint64_t landing,
    const MotionState& plan, const std::uint64_t start, const std::uint32_t interval, const std::uint32_t windows,
    const math::Vec3 position, const math::Fixed yaw);

// PC-09: until landing, a completed sliced search is visible only while its unit still waits for it.
[[nodiscard]] inline const SessionStorePaths::SlicedSearch* published_search(const SessionStorePaths& paths,
    const LiveUnit& unit) {
    if (!unit.formation || !unit.formation->sliced) return nullptr;
    const auto found = paths.searches.find(unit.state.entity_id);
    return found != paths.searches.end() && found->second.plan ? &found->second : nullptr;
}

// The caller has either active motion or a published search. FM-10 clips ordinary waits at the plan frame.
[[nodiscard]] inline core::Result<std::vector<Prediction>> sample_tracking(const LiveUnit& unit,
    const SessionStorePaths::SlicedSearch* ahead, const math::Fixed yaw, const std::uint64_t start,
    const std::uint32_t interval, const std::uint32_t windows) {
    if (ahead) {
        const auto* current = unit.motion && unit.motion->kind != MotionKind::none ? &*unit.motion : nullptr;
        return sample_ahead(current, ahead->frame, *ahead->plan, start, interval, windows, unit.state.position, yaw);
    }
    const auto clip = unit.formation ? std::optional(unit.formation->frame) : std::nullopt;
    return sample_windows(*unit.motion, start, interval, windows, unit.state.position, yaw, clip);
}

[[nodiscard]] core::Result<void> ensure_view(Tracking& tracking, const MotionTable& table,
    const UnitStage& staged, const std::array<bool, 4>& rebuilt, const std::size_t index);

// Updates one unit's leaves in an already-built view whose start_frame matches `use_fresh`;
// resets the cached view if the unit is not present (e.g. newly spawned) or suspended.
[[nodiscard]] core::Result<void> update_view_unit(Tracking& tracking, const MotionTable& table,
    const std::size_t index, const EntityId unit_id, const LiveUnit& unit, const bool use_fresh);

[[nodiscard]] core::Result<void> ensure_statics(
    Tracking& tracking, const MotionTable& table, const UnitStage& staged);

[[nodiscard]] core::Result<void> advance(LiveUnit& unit, const MotionProfile* profile, const std::uint64_t tick);

// WR-90: the turn-in-place profile of a craft that is at rest at the retreat click (its own rate of turn, no slowdown).
[[nodiscard]] inline MotionProfile craft_turn_profile(const CraftProfile& craft) noexcept {
    MotionProfile profile;
    profile.type_id = craft.type_id;
    profile.rate_of_turn = craft.rate_of_turn;
    profile.turn_in_place_slowdown = math::Fixed::from_raw(math::Fixed::scale);
    profile.roll_rate = craft.roll_rate;
    profile.bank_angle = craft.bank_angle;
    return profile;
}

[[nodiscard]] core::Result<math::Mat3x4> level_transform(LiveUnit& unit);

[[nodiscard]] core::Result<math::Mat3x4> unit_transform(LiveUnit& unit);
// Immutable geometry readers must never update a shared victim's placement cache.
[[nodiscard]] core::Result<math::Mat3x4> unit_transform(const LiveUnit& unit);

// The first frame of the window that holds `frame` when windows roll every `interval` frames
// from `anchor` (the object tracking layer's service step, research E71-13).
[[nodiscard]] constexpr std::uint64_t rolled_start(
    const std::uint64_t anchor, const std::uint64_t frame, const std::uint32_t interval) noexcept {
    return frame <= anchor ? anchor : anchor + (frame - anchor) / interval * interval;
}

// Tracked units in the dynamic layers, as (layer, ID) in ascending order: a change marks the
// layer for rebuilding like a submission (AV-03).
template <typename Units>
[[nodiscard]] std::vector<std::pair<std::size_t, EntityId>> layer_members(const MotionTable& table, const Units& units) {
    std::vector<std::pair<std::size_t, EntityId>> members;
    for (const auto& unit : units) {
        if (const auto* footprint = held_footprint(table, unit.state.type_id)) {
            if (const auto index = dynamic_layer_index(footprint->layer)) {
                members.emplace_back(*index, unit.state.entity_id);
            }
        }
    }
    std::sort(members.begin(), members.end());
    return members;
}

} // namespace eawr::sim::tactical::session_detail
