#include "pathfind_search_internal.hpp"

#include <optional>
#include <string>

namespace eawr::sim::tactical::pathfind_detail {

[[nodiscard]] Fixed reduced_speed(Calc& calc, const MotionProfile& limits, const Vec3 position, const Fixed yaw,
    const Fixed speed, const Vec3 target);

Search::Search(const MotionTable& table, const MotionProfile& limits, const Footprint& footprint, const CollisionWorld& world,
        const EntityId entity, const std::uint64_t tick, const Vec3 position, const Fixed yaw, const Fixed speed,
        const Vec3 target, const PathSearchMode mode, SearchScratch& scratch, const bool through_hazards,
        const std::optional<Vec3> filter_destination)
        : table_(table), limits_(limits), footprint_(footprint), world_(world), entity_(entity), tick_(tick),
          position_(position), yaw_(yaw), speed_(speed), target_(target), mode_(mode),
          through_hazards_(through_hazards), filter_destination_(filter_destination.value_or(target)), scratch_(scratch) {
        work_.stats.entity = entity;
        work_.stats.fleet_repair = !world.reserved.empty();
    }

bool Search::run(const std::uint64_t until) {
        if (!started_) {
            started_ = true;
            prelude();
        }
        while (!outcome_) {
            if (running_) {
                const auto step = finder_->resume(farthest_, nodes_, until);
                if (step == Finder::Step::running) return false;
                running_ = false;
                if (step == Finder::Step::found) {
                    finish(true);
                } else if (!finder_->ok()) {
                    finish(false);
                } else {
                    next_try();
                }
                continue;
            }
            if (segment_ == segment_count_) {
                finish(false);
                continue;
            }
            const auto& segment = segments_[segment_];
            if (attempt_ == segment.tries) {
                if (++segment_ < segment_count_) start_segment();
                continue;
            }
            const Fixed weight = calc_.div(whole(1), previous_coefficient_);
            if (attempt_ >= segment.first_try) {
                const auto step = finder_->begin(config_, weight, nodes_);
                if (step == Finder::Step::found) {
                    finish(true);
                    continue;
                }
                if (step == Finder::Step::running) {
                    running_ = true;
                    continue;
                }
                if (!finder_->ok()) {
                    finish(false);
                    continue;
                }
            }
            next_try();
        }
        return true;
    }

// Use the original full circles and ignore the fleet as before. In a closed
// area the original answer is the requested point. This last pass cannot
// initiate another clearance retry, even if its route has no solution.
void Search::original_destination() {
    original_destination_ = true;
    nodes_.clear();
    segment_ = 0;
    farthest_ = {};
    prelude();
}

void Search::prelude() {
        if (!table_.avoidance || !motion_detail::within_coordinates(position_) || !motion_detail::within_coordinates(target_)
            || tick_ > max_ticks) {
            outcome_ = core::Result<MotionState>::success(MotionState{});
            return;
        }
        const auto& rules = *table_.avoidance;
        original_filter_ = context_filter(calc_, work_, boxes_, world_, footprint_, entity_,
            whole(static_cast<std::int64_t>(tick_)), {position_.x, position_.y},
            {filter_destination_.x, filter_destination_.y}, through_hazards_);
        // A group's centre path first moves the target to its nearest open position (AV-19), then
        // plans to it in the unit's height (MV-11); the 40-unit rule measures the moved target.
        const auto candidate = open_position(calc_, work_, boxes_, rules, footprint_, world_, entity_,
            whole(static_cast<std::int64_t>(tick_)), {position_.x, position_.y}, {target_.x, target_.y}, world_.fleet, original_filter_,
            original_destination_ ? std::span<const ParkingSlot>{} : world_.reserved, yaw_,
            circle_retry_ || original_destination_ ? ParkingPass::circle : ParkingPass::normal);
        const bool changed = !original_destination_ && (!world_.reserved.empty()
            || (footprint_.parking_side.raw() > 0 && footprint_.parking_side < footprint_.parking_room));
        if (!candidate && calc_.ok() && changed) return original_destination();
        open_ = candidate.value_or(Vec2{target_.x, target_.y});
        const Vec3 end{open_.x, open_.y, position_.z};
        length_ = calc_.length(calc_.sub(end.x, position_.x), calc_.sub(end.y, position_.y));
        if (!calc_.ok()) {
            outcome_ = core::Result<MotionState>::failure(calc_.error("move plan"));
            return;
        }
        if (!motion_detail::within_coordinates(end) || length_ < min_move_length) {
            if (changed) return original_destination();
            // research E71-22: no path under 40 units, the move ends
            outcome_ = core::Result<MotionState>::success(MotionState{});
            return;
        }
        start_yaw_ = clamp180(yaw_);
        Config config;
        config.mask = original_filter_;
        config.max_speed = motion_detail::turning_speed(limits_, position_, start_yaw_, speed_, end);
        if (config.max_speed.raw() > 0) config.straight_cap = limits_.max_speed;
        else config.max_speed = reduced_speed(calc_, limits_, position_, start_yaw_, speed_, end);
        config.rate_of_turn = limits_.rate_of_turn;
        config.radius = footprint_.radius;
        config.x_extent = footprint_.x_extent;
        config.y_extent = footprint_.y_extent;
        config.max_expansions = rules.max_expansions;
        if (!calc_.ok()) {
            outcome_ = core::Result<MotionState>::failure(calc_.error("move speed"));
            return;
        }
        finder_.emplace(table_, rules, limits_, footprint_, world_, entity_, whole(static_cast<std::int64_t>(tick_)),
            position_, start_yaw_, speed_, end, work_, boxes_, scratch_);
        if (mode_ == PathSearchMode::exact) {
            segments_[0] = {config, 0, rules.tries};
            segment_count_ = 1;
        } else {
            // PC-06: FoC's first two tries as they are; FoC's later tries with the estimate weighted.
            Config weighted = config;
            weighted.estimate_weight = bounded_estimate_weight;
            segments_[0] = {config, 0, bounded_weighted_try};
            segments_[1] = {weighted, bounded_weighted_try, rules.tries};
            segment_count_ = 2;
        }
        start_segment();
    }

void Search::start_segment() {
        attempt_ = 0;
        previous_coefficient_ = whole(1);
        config_ = segments_[segment_].config;
    }

void Search::next_try() {
        const auto& rules = *table_.avoidance;
        previous_coefficient_ = config_.path_cost_coefficient;
        config_.allow_wait = false;
        config_.only_finish_on_end = false;
        if (attempt_ != 0) {
            config_.rotation_coefficient = calc_.add(config_.rotation_coefficient, rules.failure_rotation);
            config_.forward_coefficient = calc_.add(config_.forward_coefficient, rules.failure_forward);
            config_.max_expansions = static_cast<std::uint32_t>(
                calc_.mul(rules.failure_expansions, whole(config_.max_expansions)).raw() / Fixed::scale);
            if (attempt_ > 1) {
                config_.distance_cutoff = std::max(
                    calc_.add(config_.distance_cutoff, calc_.mul(length_, rules.failure_cutoff)), farthest_);
                config_.path_cost_coefficient = calc_.mul(config_.path_cost_coefficient, rules.path_cost_coefficient);
                if (attempt_ > 2) {
                    config_.penalize_filtered = original_filter_ == collision_all;
                    config_.mask = static_cast<std::uint8_t>(collision_static | collision_moving);
                    if (attempt_ > 3) {
                        // Recover AV-17 once, then apply the usual successive speed reductions.
                        // Checkpoint replay reaches this transition from the same frozen inputs.
                        if (config_.straight_cap.raw()) {
                            config_.straight_cap = {};
                            config_.max_speed = reduced_speed(calc_, limits_, position_, start_yaw_, speed_,
                                {open_.x, open_.y, position_.z});
                        }
                        config_.max_speed = calc_.mul(config_.max_speed, half);
                    }
                }
            }
        }
        ++attempt_;
        if (!calc_.ok()) finish(false);
    }

void Search::finish(const bool found) {
        if (!finder_->ok()) {
            outcome_ = core::Result<MotionState>::failure(finder_->error());
            return;
        }
        if (!calc_.ok()) {
            outcome_ = core::Result<MotionState>::failure(calc_.error("move retry"));
            return;
        }
        if (!found && !original_destination_ && (!world_.reserved.empty()
            || (footprint_.parking_side.raw() > 0 && footprint_.parking_side < footprint_.parking_room)))
            return original_destination();
        MotionState state;
        if (found && nodes_.size() >= 2) {
            // A detour can end broadside to the predicted approach. Check the actual last
            // node. One circle retry is safe for any new bearing. Keep the expansion cursor
            // cumulative so a slice restored mid-retry replays both searches.
            const auto& end = nodes_.back().position;
            const bool missed = end.x != open_.x || end.y != open_.y;
            if (!original_destination_ && (missed || (!circle_retry_ && !footprint_.parking_yaw)) && footprint_.parking_side.raw() > 0
                && footprint_.parking_side < footprint_.parking_room) {
                auto arrival = footprint_;
                if (!arrival.parking_yaw) arrival.parking_yaw = nodes_.back().yaw;
                const auto clear = open_position(calc_, work_, boxes_, *table_.avoidance, arrival, world_, entity_,
                    whole(static_cast<std::int64_t>(tick_)), {position_.x, position_.y}, {end.x, end.y},
                    world_.fleet, original_filter_, world_.reserved, yaw_, ParkingPass::verify);
                if (!calc_.ok()) {
                    outcome_ = core::Result<MotionState>::failure(calc_.error("arrival clearance"));
                    return;
                }
                if (!clear) {
                    if (circle_retry_) return original_destination();
                    circle_retry_ = true;
                    nodes_.clear();
                    segment_ = 0;
                    farthest_ = {};
                    prelude();
                    return;
                }
            }
            state.kind = MotionKind::path;
            state.start_tick = tick_;
            state.start_position = position_;
            state.start_yaw = start_yaw_;
            state.start_speed = speed_;
            state.target = {open_.x, open_.y, target_.z};
            state.nodes = std::move(nodes_);
        }
        // FC-68: only exhaustion, not an already-close/invalid prelude, starts the retry clock.
        exhausted_ = !found;
        outcome_ = core::Result<MotionState>::success(std::move(state));
    }
// Runs `search` until it ends or reaches `until` and reports the call's work (PathSearchStats).
bool run_reported(Search& search, const std::uint64_t until, const PathSearchPart part, PathSearchStats* const stats) {
    auto& work = search.work();
    const auto before = work.stats;
    const auto began = work.now();
    const bool ended = search.run(until);
    work.stats.total_ticks += work.now() - began;
    PathSearchStats call = work.stats;
    if (part == PathSearchPart::slice) {
        // A slice reports its own share of the search's work.
        call.tries -= before.tries;
        call.expansions -= before.expansions;
        call.children -= before.children;
        call.queries -= before.queries;
        call.endpoint_points -= before.endpoint_points;
        call.windows -= before.windows;
        call.leaves -= before.leaves;
        call.narrow -= before.narrow;
        call.total_ticks -= before.total_ticks;
        call.query_ticks -= before.query_ticks;
        call.set_ticks -= before.set_ticks;
    }
    call.part = part == PathSearchPart::slice && ended ? PathSearchPart::last_slice
        : part == PathSearchPart::whole && !ended      ? PathSearchPart::abandoned
                                                       : part;
    if (work.probe != nullptr) work.probe->searched(call);
    if (stats != nullptr) *stats = call;
    return ended;
}

} // namespace eawr::sim::tactical::pathfind_detail

namespace eawr::sim::tactical {
using namespace pathfind_detail;

// The sliced search owns copies of what it reads: the unit's layer view and the static layer
// as they were when it started, its limits and footprint, and its own scratch.
struct SlicedPathSearch::State {
    State(const MotionTable& table, const MotionProfile& limits_in, const Footprint& footprint_in,
        const CollisionWorld& world_in, const EntityId entity, const std::uint64_t tick, const Vec3 position, const Fixed yaw,
        const Fixed speed, const Vec3 target, const bool through_hazards, const std::optional<Vec3> filter_destination)
        : limits(limits_in), footprint(footprint_in),
          input{limits_in, footprint_in, {}, {}, world_in.interval, false, false, entity, tick,
              position, target, yaw, speed, through_hazards, filter_destination, 0, false, false, search_layout},
          search(table, limits, footprint, world, entity, tick, position, yaw, speed, target, PathSearchMode::bounded,
              scratch, through_hazards, filter_destination) {
        world.interval = world_in.interval;
        world.fleet = world_in.fleet;
        world.ignore_fleet_in_transit = world_in.ignore_fleet_in_transit;
        world.map_bounds = world_in.map_bounds;
        if (const auto index = dynamic_layer_index(footprint.layer); index && world_in.layers[*index] != nullptr) {
            layer = *world_in.layers[*index];
            world.layers[*index] = &layer;
        }
        if (world_in.statics != nullptr) {
            statics = *world_in.statics;
            world.statics = &statics;
        }
    }
    MotionProfile limits;
    Footprint footprint;
    TrackingLayerView layer;
    std::vector<TrackedLeaf> statics;
    CollisionWorld world;
    SearchScratch scratch;
    Checkpoint input;
    Search search;
};

SlicedPathSearch::SlicedPathSearch(const MotionTable& table, const MotionProfile& limits, const Footprint& footprint,
    const CollisionWorld& world, const EntityId entity, const std::uint64_t tick, const Vec3 position, const Fixed yaw,
    const Fixed speed, const Vec3 target, const bool through_hazards, const std::optional<Vec3> filter_destination)
    : state_(std::make_unique<State>(table, limits, footprint, world, entity, tick, position, yaw, speed, target,
          through_hazards, filter_destination)) {}

SlicedPathSearch::SlicedPathSearch(SlicedPathSearch&&) noexcept = default;
SlicedPathSearch& SlicedPathSearch::operator=(SlicedPathSearch&&) noexcept = default;
SlicedPathSearch::~SlicedPathSearch() = default;

bool SlicedPathSearch::run(const std::uint64_t expansions, PathSearchStats* const stats) {
    state_->input.started = true;
    auto& search = state_->search;
    if (search.ended()) return true;
    const auto spent = search.work().stats.expansions;
    const auto until = expansions > unlimited - spent ? unlimited : spent + expansions;
    return run_reported(search, until, PathSearchPart::slice, stats);
}

bool SlicedPathSearch::ended() const noexcept { return state_->search.ended(); }
bool SlicedPathSearch::exhausted() const noexcept { return state_->search.exhausted(); }

core::Result<MotionState> SlicedPathSearch::result() const {
    if (!state_->search.ended()) {
        return core::Result<MotionState>::failure(
            core::Diagnostic{"sim.tactical.path_search_running", core::Severity::error, "the sliced path search has not ended", {}, {}, {}, {}});
    }
    return state_->search.outcome();
}

std::uint64_t SlicedPathSearch::expansions() const noexcept { return state_->search.work().stats.expansions; }

std::size_t SlicedPathSearch::held_bytes() const noexcept {
    std::size_t bytes = sizeof(State) + state_->statics.capacity() * sizeof(TrackedLeaf);
    for (const auto& window : state_->layer.windows) bytes += window.capacity() * sizeof(TrackedLeaf);
    bytes += state_->world.fleet.capacity() * sizeof(EntityId);
    bytes += state_->layer.windows.capacity() * sizeof(std::vector<TrackedLeaf>);
    bytes += state_->scratch.components.capacity() * sizeof(Component);
    bytes += state_->scratch.records.held_bytes() + state_->scratch.open.held_bytes();
    return bytes;
}

bool SlicedPathSearch::uses_fleet_rules() const noexcept {
    return !state_->world.fleet.empty() || state_->footprint.parking_room.raw() > 0
        || state_->limits.turning_floor.raw() > 0;
}

SlicedPathSearch::Checkpoint SlicedPathSearch::checkpoint() const {
    auto saved = state_->input;
    saved.layer = state_->layer;
    saved.fleet = state_->world.fleet;
    saved.ignore_fleet_in_transit = state_->world.ignore_fleet_in_transit;
    saved.statics = state_->statics;
    saved.has_layer = std::any_of(state_->world.layers.begin(), state_->world.layers.end(), [](const auto* layer) { return layer != nullptr; });
    saved.has_statics = state_->world.statics != nullptr;
    saved.expansions = expansions();
    saved.started = state_->input.started;
    saved.ended = ended();
    return saved;
}

core::Result<SlicedPathSearch> SlicedPathSearch::from_checkpoint(const MotionTable& table, const Checkpoint& saved,
    const std::optional<MoveBounds>& map_bounds) {
    const auto invalid = [] {
        return core::Result<SlicedPathSearch>::failure(core::Diagnostic{"EAWR-SIM-0305", core::Severity::error,
            "invalid sliced-search checkpoint", {}, {}, {}, {}});
    };
    if (saved.layout != search_layout) {
        return core::Result<SlicedPathSearch>::failure(core::Diagnostic{"EAWR-SIM-0305", core::Severity::error,
            "sliced-search checkpoint of search layout " + std::to_string(saved.layout) + ", this build reads "
                + std::to_string(search_layout), {}, {}, {}, {}});
    }
    if (saved.tick > max_ticks || saved.expansions > 100000000U || saved.interval == 0) return invalid();
    CollisionWorld world;
    if (saved.fleet.size() > max_units_per_command || !std::is_sorted(saved.fleet.begin(), saved.fleet.end())) return invalid();
    world.fleet = saved.fleet;
    world.ignore_fleet_in_transit = saved.ignore_fleet_in_transit;
    world.interval = saved.interval;
    world.map_bounds = map_bounds;
    if (saved.has_layer) {
        const auto index = dynamic_layer_index(saved.footprint.layer);
        if (!index) return invalid();
        world.layers[*index] = &saved.layer;
    }
    if (saved.has_statics) world.statics = &saved.statics;
    SlicedPathSearch restored(table, saved.limits, saved.footprint, world, saved.entity, saved.tick,
        saved.position, saved.yaw, saved.speed, saved.target, saved.through_hazards, saved.filter_destination);
    // Completion can require a terminal queue pop after the last counted
    // expansion. Rebuild that terminal state too, then verify the exact cursor.
    if (saved.started) static_cast<void>(restored.run(saved.ended ? unlimited : saved.expansions));
    if (restored.expansions() != saved.expansions || restored.ended() != saved.ended) return invalid();
    return core::Result<SlicedPathSearch>::success(std::move(restored));
}


} // namespace eawr::sim::tactical
