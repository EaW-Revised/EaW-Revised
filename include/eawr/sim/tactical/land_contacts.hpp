#pragma once

#include "eawr/sim/tactical/land_path.hpp"

#include <cstdint>
#include <limits>

namespace eawr::sim::tactical {

inline constexpr std::uint8_t land_contact_retry_visits = 30; // WLPA-92
// WLPA-97: search passes a pair may spend without real progress before its failed attempts are no longer forgotten. A crowd
// that thins out needs few (stock group orders: six tries or fewer for nearly every pair); a pair that never parts goes on.
inline constexpr std::uint64_t land_contact_search_budget = 12;

enum class LandContactKind : std::uint8_t { terrain, stopped_stopped, moving_stopped, moving_moving };
// LR3-08 / WLPA-56: state dispatch is retained independently of geometry and path outcomes.
enum class LandContactState : std::uint8_t {
    initial, resolving, resolved, unresolvable, retry_later, path_around, repulsion,
    existing_path, no_action, attack, pass, follower_speed, infantry_push,
    same_direction_speed, offset_exchange, deadlocked, recovery,
    fleeing // LC-110: idle infantry runs clear of an approaching crusher
};
enum class LandContactSearch : std::uint8_t { none, quota_denied, no_route, found, install_rejected, installed };
enum class LandContactRoute : std::uint8_t { ordinary, pass, escape_aligned, escape_opposed };

// WLPA-57: the route a push must clear. Discovery has its own look-ahead.
// Derived from the current content and actor type, never part of a saved contact.
struct LandPushPrediction {
    math::Fixed seconds{}, minimum_distance{};
};

struct LandContactSettings {
    std::uint64_t complexity_quota{};
    std::uint32_t reset_interval{};
    math::Fixed prediction_seconds{}, minimum_prediction_distance{};
    // HC-01: defaults from the debug build; authored GameConstants override them.
    math::Fixed stopped_overlap{math::Fixed::from_raw(15 * math::Fixed::scale / 100)};
    friend bool operator==(const LandContactSettings&, const LandContactSettings&) = default;
};

// WLPA-97: a pair row's real-progress baseline for a body without a moving order (no baseline yet, not a zero distance).
inline constexpr math::Fixed land_contact_no_gap = math::Fixed::from_raw(std::numeric_limits<std::int64_t>::max());

struct LandContact {
    // Canonical member IDs are the stable contact identity; second==0 means terrain.
    EntityId first{}, second{}, primary{}, route_actor{}, recorded_member{};
    LandContactKind kind{LandContactKind::terrain};
    LandContactState state{LandContactState::initial};
    LandContactSearch search{LandContactSearch::none};
    LandContactRoute route{LandContactRoute::ordinary};
    math::Fixed score{};
    math::Vec2 terrain_target{};
    std::optional<math::Fixed> first_speed_limit, second_speed_limit;
    std::uint8_t deadlock_remaining{30}, search_passes{};
    std::uint8_t retry_remaining{land_contact_retry_visits};
    std::uint64_t first_progress{}, second_progress{}, charged_nodes{};
    bool first_stopped{}, second_stopped{}, search_succeeded{}, installed{}, motion_observed{};
    // WLPA-97: one resolution attempt of this row failed (kept until real progress; entering a deadlock keeps it, #6845). A
    // second failure takes the terminal rung. Also LR3-07: the deadlock-entry visit escapes as ordinary service; an escape
    // retry after a failure waits the retry count and joins quota admission.
    bool retry_failed{};
    // WLPA-105: the tick at which this row starts its resolution again (zero: none). Set when the body that a moving pair's
    // route goes round takes a new order path; a later order moves it on.
    std::uint64_t restart_tick{};
    friend bool operator==(const LandContact&, const LandContact&) = default;
};

// LR3-11: no elapsed-time input. Nonqualifying visits preserve the counter.
[[nodiscard]] bool land_deadlock_visit(LandContact& contact, math::Fixed first_assigned,
    math::Fixed second_assigned, math::Fixed first_collision, math::Fixed second_collision,
    math::Fixed first_acceleration, math::Fixed second_acceleration, bool pair_valid, bool progressed) noexcept;

} // namespace eawr::sim::tactical
