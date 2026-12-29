#pragma once

// Draw-slot and clone state, including death playback and S-foil clips.

#include "battle_scene.hpp"
#include "eawr/battle/arrival_plan.hpp"
#include "eawr/presentation/animation/s_foil.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/sim/commands.hpp"
#include "eawr/sim/math/fixed.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {

namespace live_session {

struct ArrivalSlotState final {
    battle::ArrivalPlan plan;
    const vfs::Vfs* filesystem{};
    const data::Catalog* catalog{};
    BattleScene* population{};
    GodotRenderer* renderer{};
    std::size_t remaining{}, grown{};
    std::size_t frame_grown{};
    double growth_ms{};
    double warm_ms{};
    std::size_t warm_requested{}, warm_admitted{};
    std::uint64_t warm_estimated_bytes{}, warm_available_bytes{};
    bool warm_complete{true}, warm_probe_available{}, warm_budget_off{};
    std::uint64_t warm_resident_bytes{};
    std::uint64_t launch_read_bytes{}, frame_launch_read_bytes{};
    bool warm_out_of_memory{};
    // #5097 PR 2 (hangars of queued, pooled and called-in ships): totals for the report, and this frame's main-thread
    // time and slots for the frame trace.
    std::size_t hangar_planned{}, hangar_recipes{}, hangar_copies{}, hangar_skipped{}, hangar_late{};
    std::uint64_t hangar_proxy_bytes{}, hangar_recipe_bytes{};
    double hangar_total_ms{}, hangar_worst_ms{}, hangar_frame_ms{};
    std::size_t hangar_frame_slots{};
    BattleScene::AheadStats hangar_ahead; // the scene's read-ahead totals after the last recipe commit
    std::map<std::pair<sim::tactical::PlayerId, std::string>, std::string> warm_fallbacks;
    std::vector<sim::EntityId> undrawn;
    std::set<std::pair<sim::tactical::PlayerId, sim::tactical::TypeId>> purchases;
    std::set<std::pair<sim::tactical::PlayerId, sim::tactical::TypeId>> failed;
    std::string failure;
};

struct CloneFrame final {
    BattleScene::LivePose pose;
    std::optional<animation::DeathFrame> death;
};

struct LaunchSlot {
    sim::tactical::TypeId type{};
    std::size_t ship{};
    bool bound{};
    std::optional<std::size_t> clone;  // index in launch_clones_
    sim::tactical::TypeId required_station{};
    sim::tactical::PlayerId station_owner{};
    // #4218: the slot as the reservation policy would hold it (terminal-retired sources stay reserved).
    // Only the seed identity reads this; `bound` is the real binding, which frees at once for a terminal source.
    bool shadow_bound{};
};

// #4218: the slot a launched unit takes its particle seeds and idle start from, and whether the shadow
// pool holds it now (false after the unit released it, or when the physical slot stands in for the shadow).
struct SlotIdentity final {
    std::size_t ship{};
    bool held{};
};

struct PlacementClone {
    sim::tactical::TypeId type{};
    std::size_t ship{};
    sim::math::Vec3 offset{};
    sim::math::Fixed layer_z{};
};

struct DeathClone final {
    std::size_t ship{};
    std::string type;
    std::string clip;  // empty: no clip of the type; the clone keeps its pose
    bool remove_upon_death{};
    animation::DeathPlayback playback{};
    bool own_type{}; // UA-13: no Death_Clone entry, a copy of the unit itself
    bool infantry_copy{};
    bool end_effects{}; // UA-17: the type names an end explosion or an end sound
    std::optional<std::uint32_t> damage_alternate{}; // UA-18: the damage look of a wreck, which has no health left
};

struct ActiveClone final {
    sim::EntityId unit{};
    std::uint64_t death_tick{};  // the first completed tick without the unit
    BattleScene::LivePose pose;
    // Elapsed clone tick after emitter catch-up approved terminal retirement.
    std::optional<std::uint64_t> hidden_since;
    // Frozen once before the live slot can be rebound. Released when the blend ends.
    std::vector<animation::BonePose> last_stance{};
    // The death clip position sound rows were last read at, in land clip subdivisions; -1 before the first.
    std::int64_t sound_position{-1};
    // WLAN-19: the side that owned the unit when it died; a presence clone counts for it.
    std::optional<sim::tactical::PlayerId> owner{};
};

using animation::SFoil;

} // namespace live_session
} // namespace eawr::presentation::godot_backend
