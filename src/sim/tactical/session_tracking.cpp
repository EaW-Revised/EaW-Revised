#include "eawr/core/load_profile.hpp"
#include "eawr/sim/tactical/session.hpp"

#include "eawr/sim/tactical/formation.hpp"
#include "eawr/sim/tactical/pathfind.hpp"

#include "../math/wide.hpp"
#include "../replay_internal.hpp"
#include "combat_internal.hpp"
#include "blast_internal.hpp"
#include "fighters_internal.hpp"
#include "motion_internal.hpp"
#include "orders_internal.hpp"
#include "pathfind_internal.hpp"
#include "staging.hpp"
#include "session_impl.hpp"
#include "session_services.hpp"
#include "tactical_internal.hpp"

#include "../../../third_party/entt/single_include/entt/entt.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>


namespace eawr::sim::tactical {

namespace session_detail {

// A unit the tracking system holds (AV-01, research E71-12, E71-17): a ship with a motion
// profile in a space layer, or a SPACE_OBSTACLE type.
[[nodiscard]] const Footprint* tracked_footprint(const MotionTable& table, const TypeId type) noexcept {
    const auto* footprint = table.footprint(type);
    if (footprint == nullptr || footprint->layer == SpaceLayer::none) return nullptr;
    if (!footprint->obstacle && table.find(type) == nullptr) return nullptr;
    return footprint;
}

// AV-24: in space a Use_Special_Submit_Rules type is untracked at every path and position submission.
[[nodiscard]] const Footprint* held_footprint(const MotionTable& table, const TypeId type) noexcept {
    return table.special_submit(type) ? nullptr : tracked_footprint(table, type);
}

// `clip`: a waiting group member's plan frame; later frames predict the unit held where its plan
// puts it then (FM-10).
[[nodiscard]] core::Result<std::vector<Prediction>> sample_windows(const MotionState& motion, const std::uint64_t start,
    const std::uint32_t interval, const std::uint32_t windows, const math::Vec3 position, const math::Fixed yaw,
    const std::optional<std::uint64_t> clip) {
    std::vector<Prediction> result;
    result.reserve(windows + 1U);
    for (std::uint32_t index = 0; index <= windows; ++index) {
        auto frame = start + std::uint64_t{index} * interval;
        if (clip) frame = std::min(frame, *clip);
        auto at = predict(motion, frame, position, yaw);
        if (!at) return core::Result<std::vector<Prediction>>::failure(at.error());
        result.push_back(at.value());
    }
    return core::Result<std::vector<Prediction>>::success(std::move(result));
}

// PC-09 (#613): a ship whose sliced search has ended before its landing is predicted along
// `current` (at rest when null) up to the `landing` frame and along the search's `plan` from
// then on: what FoC's layer holds for a ship that has planned (PC-02).
[[nodiscard]] core::Result<std::vector<Prediction>> sample_ahead(const MotionState* current, const std::uint64_t landing,
    const MotionState& plan, const std::uint64_t start, const std::uint32_t interval, const std::uint32_t windows,
    const math::Vec3 position, const math::Fixed yaw) {
    std::vector<Prediction> result;
    result.reserve(windows + 1U);
    for (std::uint32_t index = 0; index <= windows; ++index) {
        const auto frame = start + std::uint64_t{index} * interval;
        core::Result<Prediction> at = core::Result<Prediction>::success(Prediction{position, yaw});
        if (frame >= landing) {
            at = predict(plan, frame, position, yaw);
        } else if (current != nullptr) {
            at = predict(*current, frame, position, yaw);
        }
        if (!at) return core::Result<std::vector<Prediction>>::failure(at.error());
        result.push_back(at.value());
    }
    return core::Result<std::vector<Prediction>>::success(std::move(result));
}

// Builds the view of dynamic layer `index` from the staged units and their samples: windows
// from this frame when a submission rebuilt the layer this tick, else from its rolled anchor.
[[nodiscard]] core::Result<void> ensure_view(Tracking& tracking, const MotionTable& table,
    const UnitStage& staged, const std::array<bool, 4>& rebuilt, const std::size_t index) {
    if (tracking.views[index]) return core::Result<void>::success();
    TrackingLayerView view;
    view.start_frame = rebuilt[index] ? tracking.frame : tracking.current_start[index];
    view.windows.resize(tracking.windows);
    const std::size_t hint = std::max<std::size_t>(16, staged.size() / 8);
    for (auto& w : view.windows) w.reserve(hint);
    const auto same_pred = [](const Prediction& a, const Prediction& b) noexcept {
        return a.position == b.position && a.yaw == b.yaw;
    };
    for (const auto& [id, unit] : staged) {
        if (tracking.suspended.contains(id)) continue;
        const auto* footprint = held_footprint(table, unit.state.type_id);
        if (footprint == nullptr || dynamic_layer_index(footprint->layer) != index) continue;
        const std::vector<Prediction>* samples = nullptr;
        if (const auto found = tracking.samples.find(id); found != tracking.samples.end()) {
            const bool fresh = rebuilt[index] && !found->second.fresh.empty();
            samples = fresh ? &found->second.fresh : &found->second.current;
            if (samples->empty()) samples = nullptr;
        }
        auto yaw = yaw_degrees(unit.state.rotation);
        if (!yaw) return core::Result<void>::failure(yaw.error());
        const Prediction still{unit.state.position, yaw.value()};
        if (samples == nullptr) {
            if (tracking.windows == 0) continue;
            auto leaf = tracking_leaf(id, *footprint, still, still);
            if (!leaf) return core::Result<void>::failure(leaf.error());
            const TrackedLeaf value = leaf.value();
            for (std::uint32_t window = 0; window < tracking.windows; ++window)
                view.windows[window].push_back(value);
            continue;
        }
        TrackedLeaf last_leaf{};
        for (std::uint32_t window = 0; window < tracking.windows; ++window) {
            const auto& from = (*samples)[window];
            const auto& to = (*samples)[window + 1U];
            if (window == 0 || !same_pred(from, (*samples)[window - 1U]) || !same_pred(to, (*samples)[window])) {
                auto leaf = tracking_leaf(id, *footprint, from, to);
                if (!leaf) return core::Result<void>::failure(leaf.error());
                last_leaf = leaf.value();
            }
            view.windows[window].push_back(last_leaf);
        }
    }
    tracking.views[index] = std::move(view);
    return core::Result<void>::success();
}

[[nodiscard]] core::Result<void> update_view_unit(Tracking& tracking, const MotionTable& table,
    const std::size_t index, const EntityId unit_id, const LiveUnit& unit, const bool use_fresh) {
    if (!tracking.views[index]) return core::Result<void>::success();
    auto& view = *tracking.views[index];
    const auto expected_start = use_fresh ? tracking.frame : tracking.current_start[index];
    if (view.start_frame != expected_start || tracking.suspended.contains(unit_id) || view.windows.empty()) {
        tracking.views[index].reset();
        return core::Result<void>::success();
    }
    const auto* footprint = tracked_footprint(table, unit.state.type_id);
    if (footprint == nullptr || dynamic_layer_index(footprint->layer) != index) {
        tracking.views[index].reset();
        return core::Result<void>::success();
    }
    const auto& first = view.windows[0];
    const auto found_leaf = std::lower_bound(first.begin(), first.end(), unit_id,
        [](const TrackedLeaf& leaf, const EntityId id) { return leaf.entity < id; });
    if (found_leaf == first.end() || found_leaf->entity != unit_id) {
        tracking.views[index].reset();
        return core::Result<void>::success();
    }
    const auto pos = static_cast<std::size_t>(found_leaf - first.begin());
    const std::vector<Prediction>* samples = nullptr;
    if (const auto found = tracking.samples.find(unit_id); found != tracking.samples.end()) {
        const bool fresh = use_fresh && !found->second.fresh.empty();
        samples = fresh ? &found->second.fresh : &found->second.current;
        if (samples->empty()) samples = nullptr;
    }
    auto yaw = yaw_degrees(unit.state.rotation);
    if (!yaw) return core::Result<void>::failure(yaw.error());
    const Prediction still{unit.state.position, yaw.value()};
    const auto same_pred = [](const Prediction& a, const Prediction& b) noexcept {
        return a.position == b.position && a.yaw == b.yaw;
    };
    if (samples == nullptr) {
        auto leaf = tracking_leaf(unit_id, *footprint, still, still);
        if (!leaf) return core::Result<void>::failure(leaf.error());
        const TrackedLeaf value = leaf.value();
        for (std::uint32_t window = 0; window < tracking.windows; ++window)
            view.windows[window][pos] = value;
        return core::Result<void>::success();
    }
    TrackedLeaf last_leaf{};
    for (std::uint32_t window = 0; window < tracking.windows; ++window) {
        const auto& from = (*samples)[window];
        const auto& to = (*samples)[window + 1U];
        if (window == 0 || !same_pred(from, (*samples)[window - 1U]) || !same_pred(to, (*samples)[window])) {
            auto leaf = tracking_leaf(unit_id, *footprint, from, to);
            if (!leaf) return core::Result<void>::failure(leaf.error());
            last_leaf = leaf.value();
        }
        view.windows[window][pos] = last_leaf;
    }
    return core::Result<void>::success();
}

// The static layer's objects (one window; research E71-13, E71-17).
[[nodiscard]] core::Result<void> ensure_statics(
    Tracking& tracking, const MotionTable& table, const UnitStage& staged) {
    if (tracking.statics) return core::Result<void>::success();
    std::vector<TrackedLeaf> leaves;
    for (const auto& [id, unit] : staged) {
        if (tracking.suspended.contains(id)) continue;
        const auto* footprint = held_footprint(table, unit.state.type_id);
        if (footprint == nullptr || footprint->layer != SpaceLayer::static_object) continue;
        auto yaw = yaw_degrees(unit.state.rotation);
        if (!yaw) return core::Result<void>::failure(yaw.error());
        const Prediction still{unit.state.position, yaw.value()};
        auto leaf = tracking_leaf(id, *footprint, still, still);
        if (!leaf) return core::Result<void>::failure(leaf.error());
        leaves.push_back(leaf.value());
    }
    tracking.statics = std::move(leaves);
    return core::Result<void>::success();
}

// One frame of a unit's movement (MV-30 to MV-33): the unit goes where its plan puts it at
// `tick`, level at the sampled yaw; a finished plan leaves it at rest. Its roll banks with the
// frame's turn while it follows a plan and levels at rest (BK-02 to BK-04).
[[nodiscard]] core::Result<void> advance(LiveUnit& unit, const MotionProfile* profile, const std::uint64_t tick) {
    if (!unit.motion || profile == nullptr) {
        return core::Result<void>::success();
    }
    if (unit.motion->kind == MotionKind::none) {
        unit.speed = math::Fixed{};
        auto roll = level_roll(*profile, unit.roll);
        if (!roll) {
            return core::Result<void>::failure(roll.error());
        }
        unit.roll = roll.value();
        return core::Result<void>::success();
    }
    const auto yaw = yaw_degrees(unit.state.rotation);
    if (!yaw) {
        return core::Result<void>::failure(yaw.error());
    }
    const auto sample = sample_motion(*unit.motion, tick, unit.state.position, yaw.value());
    if (!sample) {
        return core::Result<void>::failure(sample.error());
    }
    unit.state.position = sample.value().position;
    if (sample.value().yaw != yaw.value() || !sample.value().finished) {
        auto rotation = yaw_rotation(sample.value().yaw);
        if (!rotation) {
            return core::Result<void>::failure(rotation.error());
        }
        unit.state.rotation = rotation.value();
    }
    // BK-02: every frame a plan moves the unit banks it; the frame a path ends does not
    // (MV-32), the last frame of a turn in place does unless the turn took no time.
    const auto& nodes = unit.motion->nodes;
    const bool banks = !sample.value().finished
        || (unit.motion->kind == MotionKind::turn && nodes.size() >= 2 && nodes.front().frame < nodes.back().frame);
    if (banks) {
        auto roll = bank_roll(*profile, unit.roll, yaw.value(), sample.value().yaw);
        if (!roll) {
            return core::Result<void>::failure(roll.error());
        }
        unit.roll = roll.value();
    }
    unit.speed = sample.value().speed;
    if (sample.value().finished) {
        const bool final_facing = unit.motion->kind == MotionKind::path && !unit.formation
            && unit.state.order.kind == OrderKind::move && unit.state.order.final_yaw.has_value();
        unit.motion = MotionState{};
        unit.speed = math::Fixed{};
        // MV-40: keep the ordinary path and braking, then start the arrival turn at rest.
        // A pending replacement formation must finish installing its own path first.
        if (final_facing && wrap_degrees(math::Fixed::from_raw(
                unit.state.order.final_yaw->raw() - sample.value().yaw.raw())).raw() != 0) {
            auto turn = plan_face_yaw(*profile, tick, unit.state.position, sample.value().yaw, *unit.state.order.final_yaw);
            if (!turn) return core::Result<void>::failure(turn.error());
            unit.motion = std::move(turn).value();
        }
    }
    return core::Result<void>::success();
}

// One level placement matrix in the owning movement partition, shared by later phases.
[[nodiscard]] core::Result<math::Mat3x4> level_transform(LiveUnit& unit) {
    if (unit.placement_cache && unit.placement_cache->rotation == unit.state.rotation) {
        auto& cache = *unit.placement_cache;
        cache.position = unit.state.position;
        cache.matrix.rows[0][3] = cache.position.x;
        cache.matrix.rows[1][3] = cache.position.y;
        cache.matrix.rows[2][3] = cache.position.z;
        return core::Result<math::Mat3x4>::success(cache.matrix);
    }
    auto matrix = math::to_matrix(unit.state.rotation, unit.state.position);
    ++unit.matrix_builds;
    if (matrix) unit.placement_cache = PlacementCache{unit.state.position, unit.state.rotation, matrix.value()};
    return matrix;
}

// ABF-01, BK-05: immutable scans share the banked frame without writing victim caches.
[[nodiscard]] core::Result<math::Mat3x4> unit_transform(const LiveUnit& unit) {
    if (unit.banked_placement_cache && unit.banked_placement_cache->heading == unit.state.rotation
        && unit.banked_placement_cache->roll == unit.roll) {
        auto matrix = unit.banked_placement_cache->matrix;
        matrix.rows[0][3] = unit.state.position.x;
        matrix.rows[1][3] = unit.state.position.y;
        matrix.rows[2][3] = unit.state.position.z;
        return core::Result<math::Mat3x4>::success(matrix);
    }
    const auto rotation = banked_rotation(unit.state.rotation, unit.roll);
    if (!rotation) return core::Result<math::Mat3x4>::failure(rotation.error());
    return math::to_matrix(rotation.value(), unit.state.position);
}

// WWP-73, BK-05: combat and snapshot share one banked placement in the owning partition.
[[nodiscard]] core::Result<math::Mat3x4> unit_transform(LiveUnit& unit) {
    if (unit.roll.raw() == 0) return level_transform(unit);
    if (unit.banked_placement_cache && unit.banked_placement_cache->heading == unit.state.rotation
        && unit.banked_placement_cache->roll == unit.roll) {
        auto& matrix = unit.banked_placement_cache->matrix;
        matrix.rows[0][3] = unit.state.position.x;
        matrix.rows[1][3] = unit.state.position.y;
        matrix.rows[2][3] = unit.state.position.z;
        return core::Result<math::Mat3x4>::success(matrix);
    }
    ++unit.banked_matrix_builds;
    const auto rotation = banked_rotation(unit.state.rotation, unit.roll);
    if (!rotation) {
        return core::Result<math::Mat3x4>::failure(rotation.error());
    }
    auto matrix = math::to_matrix(rotation.value(), unit.state.position);
    if (matrix) unit.banked_placement_cache = BankedPlacementCache{unit.state.rotation, unit.roll, matrix.value()};
    return matrix;
}

} // namespace session_detail

core::Result<void> TacticalSession::Impl::plan_order(LiveUnit& unit, const CommandPayload& payload, const std::uint64_t start,
    const CollisionWorld* world) const {
        if (!unit.motion) {
            return core::Result<void>::success(); // MV-03: no motion profile, the unit stays
        }
        if (std::holds_alternative<StopPayload>(payload)) {
            unit.motion = MotionState{};
            unit.speed = math::Fixed{};
            return core::Result<void>::success();
        }
        if (unit.abilities && ability_movement_disabled(*abilities.find(unit.state.type_id), *unit.abilities)) {
            unit.motion = MotionState{};
            unit.speed = math::Fixed{};
            return core::Result<void>::success();
        }
        const auto* move = std::get_if<MovePayload>(&payload);
        const auto* face = std::get_if<FacePayload>(&payload);
        if (move == nullptr && face == nullptr) {
            return core::Result<void>::success();
        }
        const auto& profile = *motion.find(unit.state.type_id);
        const auto yaw = yaw_degrees(unit.state.rotation);
        if (!yaw) {
            return core::Result<void>::failure(yaw.error());
        }
        if (face != nullptr) {
            auto plan = plan_face(profile, start, unit.state.position, yaw.value(), face->target);
            if (!plan) {
                return core::Result<void>::failure(plan.error());
            }
            unit.motion = std::move(plan).value();
            unit.speed = math::Fixed{};
            return core::Result<void>::success();
        }
        return plan_path(unit, move->destination, start, world, std::nullopt, nullptr);
    }

core::Result<MotionProfile> TacticalSession::Impl::limits_of(const LiveUnit& unit) const {
        auto factor = math::Fixed::from_raw(math::Fixed::scale);
        if (unit.durability) {
            factor = max_speed_factor(*health_profile(unit), durability.rules, *unit.durability);
        }
        // AB-24: an active ability's speed multiplier scales them the same way.
        const auto ability_speed = ability_factor(unit, AbilityModifier::speed);
        if (ability_speed.raw() != math::Fixed::scale) {
            auto scaled = math::multiply(factor, ability_speed);
            if (!scaled) return core::Result<MotionProfile>::failure(scaled.error());
            factor = scaled.value();
        }
        const auto upgraded_speed = math::multiply(factor,
            math::Fixed::from_raw(math::Fixed::scale + unit.upgrade_bonuses[5].raw()));
        if (!upgraded_speed) return core::Result<MotionProfile>::failure(upgraded_speed.error());
        factor = upgraded_speed.value();
        // WR-91: while a retreat is underway every other non-neutral owner's ships fly at their own faction's pursuit factor.
        if (const auto pursue = retreat_pursue_factor(unit); pursue.raw() != math::Fixed::scale) {
            const auto pursuing = math::multiply(factor, pursue);
            if (!pursuing) return core::Result<MotionProfile>::failure(pursuing.error());
            factor = pursuing.value();
        }
        // SMS-01: a script override replaces the type's Max_Speed before the factors above apply, the space speed multiplier
        // first among them, as the profiles carry it. A positive product is held to the type speeds' interval; zero stays
        // zero (the override and the multiplier are never negative).
        const auto* base = motion.find(unit.state.type_id);
        MotionProfile overridden;
        if (unit.script_view && unit.script_view->max_speed_override) {
            const auto requested = *unit.script_view->max_speed_override;
            auto speed = math::multiply(requested, motion.rules.speed_multiplier);
            overridden = *base;
            overridden.max_speed = requested.raw() == 0 ? math::Fixed{}
                : normalized_max_speed(speed ? speed.value() : math::Fixed::from_raw(INT64_MAX));
            base = &overridden;
        }
        auto limits = scaled_profile(*base, factor);
        // IS-05: an ion stun cuts the maximum speed only (the ability phase clears an ended stun
        // before any plan of its tick).
        if (limits && unit.ion_stun) {
            const auto cut = ion_reduction_factor(unit.ion_stun->speed_reduction);
            auto slowed = math::multiply(limits.value().max_speed, cut);
            if (!slowed) return core::Result<MotionProfile>::failure(slowed.error());
            auto profile = std::move(limits).value();
            profile.max_speed = slowed.value();
            return core::Result<MotionProfile>::success(std::move(profile));
        }
        return limits;
    }

core::Result<void> TacticalSession::Impl::plan_path(LiveUnit& unit, const math::Vec3 target, const std::uint64_t start,
    const CollisionWorld* world, const std::optional<math::Fixed> max_speed, PathSearchStats* const stats) const {
        auto planned = plan_path_within(unit, target, start, world, max_speed, stats, std::nullopt);
        if (!planned) return core::Result<void>::failure(planned.error());
        return core::Result<void>::success();
    }

core::Result<TacticalSession::Impl::PathInputs> TacticalSession::Impl::path_inputs(const LiveUnit& unit, const std::optional<math::Fixed> max_speed) const {
        const auto yaw = yaw_degrees(unit.state.rotation);
        if (!yaw) return core::Result<PathInputs>::failure(yaw.error());
        auto limits = limits_of(unit);
        if (!limits) return core::Result<PathInputs>::failure(limits.error());
        if (movement_rules.slow_only_while_turning)
            limits.value().turning_floor = movement_rules.minimum_turning_speed;
        if (max_speed) limits.value().max_speed = std::min(limits.value().max_speed, *max_speed);
        return core::Result<PathInputs>::success(PathInputs{unit.state.position, yaw.value(), unit.speed, limits.value()});
    }

core::Result<void> TacticalSession::Impl::take_plan(LiveUnit& unit, MotionState plan,
    const math::Vec3 target, const std::uint64_t start) const {
        // MV-40: a successful move can already be complete (zero distance, or AV-19's
        // short move). Failed searches retain their retry wait and never enter here.
        if (plan.kind == MotionKind::none && unit.state.order.kind == OrderKind::move && unit.state.order.final_yaw
            && motion_detail::within_coordinates(target) && motion_detail::within_coordinates(unit.state.position)) {
            const auto yaw = yaw_degrees(unit.state.rotation);
            if (!yaw) return core::Result<void>::failure(yaw.error());
            if (const auto* profile = motion.find(unit.state.type_id)) {
                auto turn = plan_face_yaw(*profile, start, unit.state.position, yaw.value(),
                    *unit.state.order.final_yaw);
                if (!turn) return core::Result<void>::failure(turn.error());
                if (turn.value().nodes.size() >= 2 && turn.value().nodes.front().yaw != turn.value().nodes.back().yaw)
                    plan = std::move(turn).value();
            }
        }
        unit.motion = std::move(plan);
        if (unit.motion->kind != MotionKind::path) {
            unit.speed = math::Fixed{};
        }
        return core::Result<void>::success();
    }

void TacticalSession::Impl::retain_path_failure(LiveUnit& unit, const math::Vec3 target,
    const std::uint64_t frame, const math::Fixed max_speed) {
        const auto previous = unit.formation;
        unit.motion = MotionState{};
        unit.speed = {};
        unit.formation = FormationWait{frame + 2U * logical_frames_per_second + 1U, target, max_speed,
            previous ? previous->order : CommandKey{}, previous ? previous->rank : 0U, false, frame};
    }

core::Result<bool> TacticalSession::Impl::plan_path_within(LiveUnit& unit, const math::Vec3 requested, const std::uint64_t start,
    const CollisionWorld* world, const std::optional<math::Fixed> max_speed, PathSearchStats* const stats,
    const std::optional<std::uint64_t> budget) const {
        // MV-51: every space move, from any order or source, ends inside the map's move bounds.
        const auto target = clamp_move_destination(requested, map_box);
        // WIN-02, WMS-02: attack/guard/formation replans share the same deployment lock.
        if (unit.abilities && ability_movement_disabled(*abilities.find(unit.state.type_id), *unit.abilities)) {
            unit.motion = MotionState{};
            unit.speed = math::Fixed{};
            return core::Result<bool>::success(true);
        }
        const auto inputs = path_inputs(unit, max_speed);
        if (!inputs) return core::Result<bool>::failure(inputs.error());
        const auto& in = inputs.value();
        if (unit.formation && unit.formation->failure_frame
            && (start <= *unit.formation->failure_frame
                || start - *unit.formation->failure_frame <= 2U * logical_frames_per_second)) {
            return core::Result<bool>::success(true);
        }
        if (max_speed && in.limits.max_speed.raw() <= 0) {
            unit.motion = MotionState{};
            unit.speed = math::Fixed{};
            return core::Result<bool>::success(true);
        }
        const auto* footprint = tracked_footprint(motion, unit.state.type_id);
        if (world != nullptr && footprint != nullptr && !footprint->obstacle) {
            // WHZ-08a: slot placement may move a formation destination out of a
            // hazard; filtering still tests the original point order endpoint.
            const auto& order = unit.state.order;
            // OR-29: a detour's point is a point endpoint too.
            const std::optional<math::Vec3> filter_destination = order.detour
                ? std::optional<math::Vec3>{clamp_move_destination(*order.detour, map_box)}
                : order.kind == OrderKind::move
                || ((order.kind == OrderKind::attack_move || order.kind == OrderKind::guard)
                    && order.target == invalid_entity_id)
                ? std::optional<math::Vec3>{clamp_move_destination(order.destination, map_box)} : std::nullopt;
            if (budget) {
                bool exhausted = false;
                auto within = SpacePathService::plan_within(motion, in.limits, *footprint, *world, unit.state.entity_id, start,
                    in.position, in.yaw, in.speed, target, *budget, stats, order.through_hazards, filter_destination, &exhausted);
                if (!within) return core::Result<bool>::failure(within.error());
                if (!within.value()) return core::Result<bool>::success(false);
                if (exhausted) {
                    retain_path_failure(unit, target, start, in.limits.max_speed);
                    return core::Result<bool>::success(true);
                }
                if (auto taken = take_plan(unit, std::move(*within.value()), target, start); !taken)
                    return core::Result<bool>::failure(taken.error());
                return core::Result<bool>::success(true);
            }
            bool exhausted = false;
            auto plan = SpacePathService::plan(
                motion, in.limits, *footprint, *world, unit.state.entity_id, start, in.position, in.yaw, in.speed, target, stats,
                PathSearchMode::bounded, order.through_hazards, filter_destination, &exhausted);
            if (!plan) return core::Result<bool>::failure(plan.error());
            if (exhausted) {
                retain_path_failure(unit, target, start, in.limits.max_speed);
                return core::Result<bool>::success(true);
            }
            if (auto taken = take_plan(unit, std::move(plan).value(), target, start); !taken)
                return core::Result<bool>::failure(taken.error());
            return core::Result<bool>::success(true);
        }
        auto plan = plan_move(in.limits, motion.rules, start, in.position, in.yaw, in.speed, target);
        if (!plan) return core::Result<bool>::failure(plan.error());
        if (auto taken = take_plan(unit, std::move(plan).value(), target, start); !taken)
            return core::Result<bool>::failure(taken.error());
        return core::Result<bool>::success(true);
    }

core::Result<TacticalSession::Impl::SlicedSearch> TacticalSession::Impl::start_sliced(const LiveUnit& unit, const math::Vec3 requested,
    const std::optional<math::Fixed> max_speed, const std::uint64_t now, const std::uint64_t frame,
    const CollisionWorld& world) const {
        const auto target = clamp_move_destination(requested, map_box); // MV-51
        // The movement phase of each tick up to `frame` advances the unit along its plan.
        LiveUnit ahead = unit;
        // MV-41: this predicts the retained path while the replacement search waits.
        // Its new order's final heading belongs to the path being planned, not this one.
        ahead.state.order.final_yaw.reset();
        for (auto tick = now + 1; tick <= frame; ++tick) {
            if (auto advanced = advance(ahead, motion.find(unit.state.type_id), tick); !advanced) {
                return core::Result<SlicedSearch>::failure(advanced.error());
            }
        }
        auto inputs = path_inputs(ahead, max_speed);
        if (!inputs) return core::Result<SlicedSearch>::failure(inputs.error());
        const auto& in = inputs.value();
        const auto* footprint = tracked_footprint(motion, unit.state.type_id);
        const auto& order = unit.state.order;
        const std::optional<math::Vec3> filter_destination = order.detour  // OR-29
            ? std::optional<math::Vec3>{clamp_move_destination(*order.detour, map_box)}
            : order.kind == OrderKind::move
            || ((order.kind == OrderKind::attack_move || order.kind == OrderKind::guard)
                && order.target == invalid_entity_id)
            ? std::optional<math::Vec3>{clamp_move_destination(order.destination, map_box)} : std::nullopt;
        auto search = SpacePathService::begin(motion, in.limits, *footprint, world, unit.state.entity_id, frame, in.position, in.yaw,
            in.speed, target, order.through_hazards, filter_destination);
        return core::Result<SlicedSearch>::success(SlicedSearch{std::move(search), frame, target, max_speed, in, std::nullopt});
    }

EntityId TacticalSession::Impl::approach_target(const LiveUnit& unit) noexcept {
        if (unit.state.order.detour) return invalid_entity_id; // OR-29: no approach while the unit flies its detour
        return order_unit(unit);
    }

EntityId TacticalSession::Impl::order_unit(const LiveUnit& unit) noexcept {
        if (!unit.motion) return invalid_entity_id;
        const auto& order = unit.state.order;
        switch (order.kind) {
        case OrderKind::attack:
        case OrderKind::attack_move:
        case OrderKind::guard:
            return order.target;
        default:
            return invalid_entity_id;
        }
    }

bool TacticalSession::Impl::approach_due(const LiveUnit& unit, const std::uint64_t tick) const noexcept {
        const auto issued = unit.state.order.issued_tick;
        return approach_target(unit) != invalid_entity_id && tick > issued
            && (tick - issued) % motion.rules.reevaluation_frames == 0;
    }

std::optional<math::Fixed> TacticalSession::Impl::targeting_range(const LiveUnit& unit) const noexcept {
    const auto base = attack_distance(unit);
    if (!base || unit.upgrade_bonuses[6].raw() == 0) return base;
    math::Fixed scaled;
    return math::try_multiply(*base, math::Fixed::from_raw(math::Fixed::scale + unit.upgrade_bonuses[6].raw()), scaled)
        ? std::optional<math::Fixed>{scaled} : base;
}

math::Fixed TacticalSession::Impl::approach_range(const LiveUnit& unit, const bool guard,
    const detail::CombatUnit* target) const noexcept {
        const auto maximum = attack_distance(unit);
        auto range = detail::approach_distance(guard, maximum, motion.rules.guard_range);
        if (guard || target == nullptr || !maximum) return range;
        // OR-03: slot mapping uses the soft radius for a hardpoint aim, otherwise the
        // smaller hard extent. This internal approach radius may reach the Q24 endpoint;
        // clipping it does not alter the stored attack range.
        auto extension = detail::target_soft_radius(&motion, *target);
        if (!detail::has_aim_hardpoint(*target)) {
            extension = {};
            const auto* geometry = target->formation_footprint ? &*target->formation_footprint : target->footprint;
            if (movement_rules.route_box != SpaceRouteBox::file && motion.route_boxes.contains(target->type_id)) {
                const auto& size = motion.route_boxes.at(target->type_id)[static_cast<std::size_t>(movement_rules.route_box)];
                extension = std::min(size.x, size.y);
            } else if (geometry != nullptr)
                extension = std::min(geometry->x_extent, geometry->y_extent);
            else if (const auto* footprint = motion.footprint(target->type_id))
                extension = std::min(footprint->x_extent, footprint->y_extent);
            else if (target->profile != nullptr && target->profile->collision) {
                const auto& box = *target->profile->collision;
                extension = math::Fixed::from_raw(std::min(box.max.x.raw() - box.min.x.raw(),
                    box.max.y.raw() - box.min.y.raw()) / 2);
            }
        }
        const auto reach = math::add(range, extension);
        return reach ? reach.value() : math::Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    }

bool TacticalSession::Impl::target_hardpoint_standing(const LiveUnit& target, const std::uint32_t index) const {
        const auto* profile = combat.find(target.state.type_id);
        if (profile == nullptr) return false;
        const auto hardpoint = std::find_if(profile->hardpoints.begin(), profile->hardpoints.end(),
            [index](const TargetHardpoint& entry) { return entry.hardpoint == index && entry.targetable; });
        if (hardpoint == profile->hardpoints.end()) return false;
        const auto* health = health_profile(target);
        return health == nullptr || !target.durability || index >= health->hardpoints.size()
            || !hardpoint_destroyed(*health, *target.durability, index);
    }

math::Vec3 TacticalSession::Impl::approach_point(const LiveUnit& unit, const bool guard, const LiveUnit& target,
    const detail::CombatUnit* target_view, const std::uint32_t hardpoint) const {
        if (guard || target_view == nullptr) return target.state.position;
        return detail::ordered_aim_point(&combat, combat.find(unit.state.type_id), *target_view, unit.state.position, hardpoint,
            unit.script_view ? unit.script_view->targeting_set : std::nullopt);
    }

core::Result<math::Vec3> TacticalSession::Impl::movement_end(const LiveUnit& unit) {
        if (!unit.motion || unit.motion->kind != MotionKind::path || unit.motion->nodes.size() < 2) {
            return core::Result<math::Vec3>::success(unit.state.position);
        }
        const auto yaw = yaw_degrees(unit.state.rotation);
        if (!yaw) return core::Result<math::Vec3>::failure(yaw.error());
        const auto last = std::max<std::int64_t>(unit.motion->nodes.back().frame.raw(), 0);
        const auto end_tick = static_cast<std::uint64_t>((last + math::Fixed::scale - 1) / math::Fixed::scale);
        auto end = predict(*unit.motion, std::max(end_tick, unit.motion->start_tick), unit.state.position, yaw.value());
        if (!end) return core::Result<math::Vec3>::failure(end.error());
        return core::Result<math::Vec3>::success(end.value().position);
    }

core::Result<math::Vec3> TacticalSession::Impl::predicted_position(
    const LiveUnit& target, const std::uint64_t frame, const std::uint64_t at) {
        if (at <= frame || !target.motion || target.motion->kind != MotionKind::path) {
            return core::Result<math::Vec3>::success(target.state.position);
        }
        const auto yaw = yaw_degrees(target.state.rotation);
        if (!yaw) return core::Result<math::Vec3>::failure(yaw.error());
        auto sample = sample_motion(*target.motion, at, target.state.position, yaw.value());
        if (!sample) return core::Result<math::Vec3>::failure(sample.error());
        return core::Result<math::Vec3>::success(sample.value().position);
    }

core::Result<math::Vec3> TacticalSession::Impl::predicted_approach_position(const LiveUnit& target,
    const math::Vec3& aim, const std::uint64_t frame, const std::uint64_t at) const {
        const auto* footprint = motion.footprint(target.state.type_id);
        const bool tracked = footprint != nullptr
            ? footprint->layer != SpaceLayer::none && footprint->layer != SpaceLayer::static_object
            : target.motion.has_value();
        if (tracked) return predicted_position(target, frame, at);
        // OR-07: resolved attachment position, or the parent when none stands.
        return core::Result<math::Vec3>::success(aim);
    }

core::Result<TacticalSession::Impl::ApproachPlan> TacticalSession::Impl::approach_mapping(
    const LiveUnit& unit, const LiveUnit& target, const math::Fixed range, const std::uint64_t frame,
    const std::optional<math::Vec3>& aim) const {
        const auto limits = limits_of(unit);
        if (!limits) return core::Result<ApproachPlan>::failure(limits.error());
        const auto target_yaw = yaw_degrees(target.state.rotation);
        if (!target_yaw) return core::Result<ApproachPlan>::failure(target_yaw.error());
        // The target's top speed on its current path; zero at rest or turning in place.
        math::Fixed target_speed{};
        if (target.motion && target.motion->kind == MotionKind::path) {
            for (const auto& node : target.motion->nodes) target_speed = std::max(target_speed, node.speed);
        }
        ApproachPlan plan;
        plan.prediction_frame = detail::prediction_frame(frame, unit.state.position, limits.value().max_speed,
            target.state.position, target_yaw.value(), target_speed, range);
        const auto predicted = predicted_approach_position(
            target, aim.value_or(target.state.position), frame, plan.prediction_frame);
        if (!predicted) return core::Result<ApproachPlan>::failure(predicted.error());
        auto slot = detail::approach_slot(unit.state.position, predicted.value(), range);
        if (!slot) return core::Result<ApproachPlan>::failure(slot.error());
        plan.slot = slot.value();
        plan.centre = predicted.value();
        const auto base = predicted_approach_position(target, target.state.position, frame, plan.prediction_frame);
        if (!base) return core::Result<ApproachPlan>::failure(base.error());
        const auto offset = detail::place_offset(plan.slot, base.value());
        if (!offset) return core::Result<ApproachPlan>::failure(offset.error());
        plan.offset = offset.value();
        plan.base = base.value();
        plan.target = aim.value_or(target.state.position);
        return core::Result<ApproachPlan>::success(plan);
    }

core::Result<std::optional<TacticalSession::Impl::ApproachPlan>> TacticalSession::Impl::approach_check(const LiveUnit& unit, const LiveUnit& target,
    const detail::CombatUnit* target_view, const std::uint64_t frame) const {
        using Checked = core::Result<std::optional<ApproachPlan>>;
        const bool guard = unit.state.order.kind == OrderKind::guard;
        const auto range = approach_range(unit, guard, target_view);
        const auto now = approach_point(unit, guard, target, target_view,
            unit.state.order.kind == OrderKind::attack ? unit.state.order.hardpoint : attack_hull);
        auto reach = core::Result<math::Fixed>::success(range);
        if (!guard && target_view != nullptr) {
            reach = detail::target_attack_distance(&motion, *target_view, unit.state.position,
                targeting_range(unit).value_or(math::Fixed{}),
                detail::has_aim_hardpoint(*target_view));
        }
        if (!reach) return Checked::failure(reach.error());
        if (within_range(unit.state.position, now, reach.value(), RangeMetric::planar)) return Checked::success(std::nullopt);
        const auto end = movement_end(unit);
        if (!end) return Checked::failure(end.error());
        const auto predicted =
            predicted_approach_position(target, now, frame,
                unit.approach ? unit.approach->prediction_frame : std::uint64_t{0});
        if (!predicted) return Checked::failure(predicted.error());
        if (within_range(end.value(), predicted.value(), range, RangeMetric::planar)) {
            return Checked::success(std::nullopt);
        }
        auto plan = approach_mapping(unit, target, range, frame, now);
        if (!plan) return Checked::failure(plan.error());
        return Checked::success(plan.value());
    }

std::vector<TrackedFootprint> TacticalSession::tracked_footprints() const {
    std::vector<TrackedFootprint> footprints;
    const auto& table = impl_->motion;
    if (domain() != BattleDomain::space || !table.avoidance) return footprints;
    const auto frame = completed_tick();
    for (const auto& unit : impl_->sorted_live()) {
        // The layers' own admission: ensure_view and ensure_statics (WR-33 leaves out arrivals).
        const auto id = unit.state.entity_id;
        const auto* footprint = session_detail::tracked_footprint(table, unit.state.type_id);
        if (footprint == nullptr || arrivals().contains(id)) continue;
        const auto yaw = yaw_degrees(unit.state.rotation);
        if (!yaw) continue;
        const auto layer = dynamic_layer_index(footprint->layer);
        const bool ship = !footprint->obstacle && layer && unit.motion;
        const auto interval = table.avoidance->tracking_interval;
        auto start = frame;
        Prediction from{unit.state.position, yaw.value()};
        Prediction to = from;
        const auto* ahead = published_search(*impl_, unit);
        if (ship && (unit.motion->kind != MotionKind::none || ahead)) {
            start = rolled_start(impl_->tracking_anchor[*layer], frame, interval);
            const auto samples = sample_tracking(unit, ahead, yaw.value(), start, interval, 1);
            if (!samples) continue;
            from = samples.value().front();
            to = samples.value().back();
        }
        const auto leaf = tracking_leaf(id, *footprint, from, to);
        if (!leaf) continue;
        TrackedFootprint result{leaf.value(), leaf.value().start, std::nullopt};
        if (start < frame) {
            pathfind_detail::Calc calc;
            const auto elapsed = motion_detail::whole(static_cast<std::int64_t>(frame - start));
            const auto t = calc.div(elapsed, motion_detail::whole(interval));
            result.centre = pathfind_detail::lerp(calc, result.leaf.start, result.leaf.end, t);
            if (!calc.ok()) continue;
        }
        if (ship) {
            // The planners' own slot radius: the group mapping's inputs. FM-09a: a ship with no speed gets no slot.
            const auto limits = impl_->limits_of(unit);
            if (limits && limits.value().max_speed.raw() > 0 && limits.value().rate_of_turn.raw() > 0)
                if (const auto radius = occupation_radius(*footprint, limits.value().max_speed, limits.value().rate_of_turn,
                        *table.avoidance)) result.parking_radius = radius.value();
        }
        footprints.push_back(result);
    }
    return footprints;
}

} // namespace eawr::sim::tactical
