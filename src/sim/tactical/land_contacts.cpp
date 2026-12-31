#include "land_phase_internal.hpp"
#include "eawr/sim/tactical/land_movement.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/core/tick_profile.hpp"

#include <algorithm>
#include <limits>
#include <numeric>
#include <tuple>

namespace eawr::sim::tactical {
namespace {
using math::Fixed;
using math::Vec2;
constexpr Fixed zero{};
constexpr auto one = Fixed::from_raw(Fixed::scale);
struct Arithmetic {
    bool valid{true};
    Fixed add(Fixed a, Fixed b) { Fixed r; valid &= math::try_add(a, b, r); return r; }
    Fixed sub(Fixed a, Fixed b) { Fixed r; valid &= math::try_subtract(a, b, r); return r; }
    Fixed mul(Fixed a, Fixed b) { Fixed r; valid &= math::try_multiply(a, b, r); return r; }
    Fixed div(Fixed a, Fixed b) { Fixed r; valid &= math::try_divide(a, b, r); return r; }
    Vec2 add(Vec2 a, Vec2 b) { return {add(a.x, b.x), add(a.y, b.y)}; }
    Vec2 sub(Vec2 a, Vec2 b) { return {sub(a.x, b.x), sub(a.y, b.y)}; }
    Vec2 mul(Vec2 a, Fixed b) { return {mul(a.x, b), mul(a.y, b)}; }
    Fixed dot(Vec2 a, Vec2 b) { return add(mul(a.x, b.x), mul(a.y, b.y)); }
    Fixed length(Vec2 a) { Fixed r; valid &= math::try_length(a, r); return r; }
};
auto key(const LandContact& c) { return std::pair{c.first, c.second}; }
bool soft_group(units::LandCollisionGroup group) { return land_soft_collision_class(group); }
// A pair already touching may separate. Otherwise the closest point of the
// segment must stay clear, including when both endpoints are outside the disc.
bool enters_disc(Arithmetic& geo, Vec2 offset, Vec2 leg, Fixed length_squared, Fixed reach) {
    const auto along = geo.dot(offset, leg);
    if (along <= zero) return false;
    const auto t = along >= length_squared ? one : geo.div(along, length_squared);
    return geo.length(geo.sub(offset, geo.mul(leg, t))) < reach;
}
bool deploying_state(LandWalkState state) {
    return state == LandWalkState::deploying || state == LandWalkState::deployed || state == LandWalkState::undeploying;
}
bool order_active(LandMoveOrder order) { return order == LandMoveOrder::following || order == LandMoveOrder::recovering; }
}

bool land_deadlock_visit(LandContact& c, Fixed x, Fixed y, Fixed cx, Fixed cy,
    Fixed ax, Fixed ay, bool pair_valid, bool progressed) noexcept {
    if (c.deadlock_remaining == 0) return true;
    c.recorded_member = 0;
    const auto fallback = Fixed::from_raw(Fixed::scale / 20); // LR3-11 code 0.05
    if (!pair_valid || progressed) return false;
    const auto tx = ax > zero ? ax : fallback;
    const auto ty = ay > zero ? ay : fallback;
    if (x < tx && y < ty && cx < tx && cy < ty) {
        c.recorded_member = c.first;
        --c.deadlock_remaining;
    }
    return c.deadlock_remaining == 0;
}

bool LandMovement::configure_contacts(LandContactSettings settings) {
    if (settings.prediction_seconds < zero || settings.minimum_prediction_distance < zero
        || settings.stopped_overlap < zero || settings.stopped_overlap > one) return false;
    state_.contact_settings = settings;
    return true;
}

core::Result<void> LandMovement::service_contacts(const LandOccupancy& grid,
    const PartitionExecutor& executor, std::uint64_t frame, std::span<const std::int64_t> squad_sides,
    std::span<const Fixed> team_gaps, std::span<const LandPushPrediction> push_predictions) {
    const auto overflow = [] { return core::Result<void>::failure(core::Diagnostic{
        std::string(math::diagnostic_codes::overflow), core::Severity::error,
        "Land contact prediction is outside fixed-point range.", {}, {}, {}, {}}); };
    if (!squad_sides.empty() && squad_sides.size() != state_.squads.size()) return core::Result<void>::failure(core::Diagnostic{
        std::string(math::diagnostic_codes::overflow), core::Severity::error,
        "Land contact sides do not match the squads.", {}, {}, {}, {}});
    if (!team_gaps.empty() && team_gaps.size() != state_.squads.size()) return core::Result<void>::failure(core::Diagnostic{
        std::string(math::diagnostic_codes::overflow), core::Severity::error,
        "Land contact team spacings do not match the squads.", {}, {}, {}, {}});
    if (!push_predictions.empty() && push_predictions.size() != state_.members.size()) return core::Result<void>::failure(core::Diagnostic{
        std::string(math::diagnostic_codes::overflow), core::Severity::error,
        "Land prediction settings do not match the members.", {}, {}, {}, {}});
    // Calling the same late barrier twice cannot reset a quota or service a deadlock twice.
    if (state_.contacts_serviced && frame <= state_.last_contact_frame) return core::Result<void>::success();
    const auto& settings = state_.contact_settings;
    if (settings.reset_interval < 2 || frame % settings.reset_interval == 0) state_.contact_complexity = 0;
    refresh_bodies();
    for (const auto& body : bodies_) if (!body.valid) return overflow();
    const auto body_count = bodies_.size();
    const auto member_index = [&](EntityId id) -> std::size_t {
        const auto at = std::lower_bound(member_order_.begin(), member_order_.end(), id,
            [&](auto i, auto value) { return state_.members[i].object < value; });
        return at != member_order_.end() && state_.members[*at].object == id ? *at : state_.members.size();
    };
    // The squad a contact endpoint acts for: a generic member's squad or the container's own.
    const auto release = [&](LandContact& c) {
        for (std::size_t index = 0; index < state_.squads.size(); ++index) {
            auto& s = state_.squads[index];
            if (s.temporary_first != c.first || s.temporary_second != c.second) continue;
            // A temporary full-destination route rejoins the original order only on completion.
            if (s.temporary_next == s.temporary_path.nodes.size() && !s.path.nodes.empty()
                && s.temporary_path.nodes.back() == s.path.nodes.back()) s.next_node = s.path.nodes.size();
            else if (!s.generic_team && order_active(s.order) && s.next_node < s.path.nodes.size()) {
                // A route released before its end (the pair no longer meets once the actor is past the blocker) leaves the base
                // tracker on the waypoint it held when the route began, often behind the squad: it walked back into the same
                // blocker and took the same route again (stock Naboo vehicle order: an AT-ST circled an idle M1 43 times). The
                // tracker resumes at the base segment the squad now stands nearest to, ahead of the old waypoint, when the
                // straight step to that segment's end is ground the squad admits. Project choice: the debug build's tracker
                // stack is not traced for an early pop.
                Arithmetic geo;
                Fixed radius;
                std::uint32_t mask = std::numeric_limits<std::uint32_t>::max();
                for (const auto member : squad_members_[index]) {
                    mask &= state_.members[member].mask;
                    radius = std::max(radius, state_.members[member].profile.radius);
                }
                auto best = s.next_node;
                Fixed nearest = land_contact_no_gap;
                for (auto k = std::max<std::size_t>(s.next_node, 1); k < s.path.nodes.size(); ++k) {
                    const auto from = s.path.nodes[k - 1], leg = geo.sub(s.path.nodes[k], from);
                    const auto off = geo.sub(s.position, from);
                    const auto along = geo.dot(leg, leg);
                    const auto t = along > zero ? std::clamp(geo.div(geo.dot(off, leg), along), zero, one) : zero;
                    const auto gap = geo.length(geo.sub(off, geo.mul(leg, t)));
                    if (!geo.valid) break;
                    if (gap < nearest) { nearest = gap; best = k; }
                }
                if (geo.valid && best > s.next_node
                    && land_segment_admitted(grid, s.position, s.path.nodes[best], radius, mask, s.occupation_width))
                    s.next_node = best;
            }
            if (s.generic_team) for (const auto member : squad_members_[index]) {
                auto& m = state_.members[member];
                if (m.temporary_next == s.temporary_path.nodes.size() && !s.path.nodes.empty()
                    && s.temporary_path.nodes.back() == s.path.nodes.back()) m.next_node = s.path.nodes.size();
                m.temporary_next = 0;
            }
            s.temporary_first = 0; s.temporary_second = 0; s.temporary_next = 0;
            s.temporary_path.nodes.clear();
            // A container that a contact pushed to an open spot has no base route: its move is complete.
            if (!s.generic_team && s.path.nodes.empty() && order_active(s.order)) s.order = LandMoveOrder::reached;
            for (const auto member : squad_members_[index]) state_.members[member].collision_lock = 0;
        }
        c.first_stopped = false; c.second_stopped = false;
        c.first_speed_limit.reset(); c.second_speed_limit.reset();
    };
    // Resolved entries from the preceding invocation are removed before service; newly resolved
    // entries below are cleaned before discovery, preserving LR1-09's late discovery boundary.
    for (auto& c : state_.contacts) if (c.state == LandContactState::resolved) release(c);
    std::erase_if(state_.contacts, [](const auto& c) { return c.state == LandContactState::resolved; });
    // WLPA-105: a row whose restart is due drops its maneuver and its holds and starts its resolution again; its failed
    // attempts and its search budget stay.
    for (auto& c : state_.contacts) if (c.restart_tick && frame >= c.restart_tick) {
        c.restart_tick = 0;
        release(c);
        c.state = LandContactState::initial; c.search = LandContactSearch::none;
        c.installed = false; c.search_succeeded = false; c.motion_observed = false; c.route_actor = 0;
        c.deadlock_remaining = 30; c.recorded_member = 0; c.retry_remaining = land_contact_retry_visits;
    }

    // WLPA-82: where a body is heading in the prediction window. A container walks its squad route; a generic member its own.
    const auto predict = [this](Arithmetic& a, const Body& body, const LandContactSettings& config) -> Vec2 {
        if (!body.moving) return body.position;
        const auto& s = state_.squads[body.squad];
        const auto& path = s.temporary_first ? s.temporary_path : s.path;
        const auto next = body.container ? (s.temporary_first ? s.temporary_next : s.next_node)
            : (s.temporary_first ? state_.members[body.member].temporary_next : state_.members[body.member].next_node);
        if (next >= path.nodes.size()) return body.position;
        const auto delta = a.sub(path.nodes[next], body.position);
        const auto length = a.length(delta);
        if (length == zero) return body.position;
        const auto travel = std::min(length, std::max(config.minimum_prediction_distance,
            a.mul(body.maximum_speed, config.prediction_seconds)));
        return a.add(body.position, a.mul(delta, a.div(travel, length)));
    };
    const auto push_profile = [&](const Body& body) {
        return body.pad || push_predictions.empty() ? LandPushPrediction{} : push_predictions[body.holder];
    };
    enum class Prediction { ordinary, discovery, recheck };
    const auto collides = [&](Arithmetic& a, const Body& x, const Body& y, const LandContactSettings& config,
                              Prediction phase) {
        if (x.terrain_only || y.terrain_only) return false;
        // Two idle bodies where one is a container: the oriented boxes must overlap by more than the stopped-pair
        // coefficient (WLPA-95). A fresh standing prediction has no forward sweep.
        if (!x.moving && !y.moving && (x.container || y.container)) return box_overlap(x, y) > config.stopped_overlap;
        const auto radius = a.add(x.radius, y.radius);
        if (radius <= zero) return false;
        const auto relative = a.sub(x.position, y.position);
        // LR3-09: an order alone supplies no forward segment on a fresh prediction. The
        // sweep's actual refusal qualifies separately, both on recheck and in discovery.
        if (x.moving != y.moving && !x.pad && !y.pad && phase != Prediction::ordinary) {
            const auto& walker = x.moving ? x : y;
            // Before the first motion barrier a retained prediction has no new walk sample to replace it.
            if (walker.speed <= zero && (phase == Prediction::discovery || state_.tick != 0))
                return a.length(relative) < radius && box_overlap(x, y) > zero;
        }
        const auto px = predict(a, x, config), py = predict(a, y, config);
        const auto delta = a.sub(a.sub(px, x.position), a.sub(py, y.position));
        const auto length = a.dot(delta, delta);
        const auto t = length > zero ? std::clamp(a.div(a.sub(zero, a.dot(relative, delta)), length), zero, one) : zero;
        if (a.length(a.add(relative, a.mul(delta, t))) >= radius) return false;
        if (x.moving == y.moving) return true;
        return x.moving ? !clear_vehicle_approach(x, y, x.position, px) : !clear_vehicle_approach(y, x, y.position, py);
    };
    // LC-110: the row of a crusher and a body that gets out of its way. Both may crush each other only when both walk.
    const auto runner = [this](const Body& x, const Body& y) -> const Body* {
        return scatters_from(x, y) ? &y : scatters_from(y, x) ? &x : nullptr;
    };
    // LC-110: such a pair looks at least as far ahead as the data says.
    auto crusher_settings = settings;
    crusher_settings.minimum_prediction_distance = std::max(settings.minimum_prediction_distance, crusher_prediction_distance_);
    // The hard radius of a body: a container's box diagonal, a single object's authored extents.
    const auto hard_radius = [](Arithmetic& a, const Body& body) {
        return body.container && !body.single ? body.radius : a.length({body.half_x, body.half_y});
    };
    // LC-110: the pair meets by the ordinary prediction, and the crusher reaches the other body within that prediction. A walking
    // body counts the crusher's half length, a standing one its half width (fitted to the captures of three crushers).
    const auto endangers = [&](Arithmetic& a, const Body& x, const Body& y) {
        const auto* prey = runner(x, y);
        if (!prey) return false;
        const auto& crusher = prey == &x ? y : x;
        const auto step = a.sub(predict(a, crusher, crusher_settings), crusher.position);
        const auto travel = a.length(step);
        if (travel == zero || !collides(a, x, y, crusher_settings, Prediction::ordinary)) return false;
        const auto ahead = a.div(a.dot(a.sub(prey->position, crusher.position), step), travel);
        return ahead <= a.add(a.add(travel, prey->moving ? crusher.half_x : crusher.half_y), hard_radius(a, *prey));
    };
    // What the contact rules see: two bodies that pass through each other have no row, except the pair above.
    const auto meets = [&](Arithmetic& a, const Body& x, const Body& y, const LandContactSettings& config, Prediction phase) {
        if (airborne(x) || airborne(y)) return false;
        return passes_through(x, y) ? endangers(a, x, y) : collides(a, x, y, config, phase);
    };
    // WLPA-57/83: the repulsion row completes when the peer is strictly behind the mover's facing plane by the summed
    // radii (1.3 times for a moving pair), or when the pair is out of steering reach and no longer predicted to meet.
    const auto repulsion_done = [](Arithmetic& a, const Body& x, const Body& y, bool predicts) {
        const auto sum = a.add(x.radius, y.radius);
        const auto reach = a.mul(sum, Fixed::from_ratio(13, 10).value());
        const auto behind = [&](const Body& mover, const Body& peer, Fixed factor) {
            const auto axis = math::sin_cos_turn(mover.facing);
            return a.dot(a.sub(peer.position, mover.position), {axis.cosine, axis.sine}) < a.sub(zero, a.mul(sum, factor));
        };
        if (x.moving && y.moving) {
            if (behind(x, y, Fixed::from_ratio(13, 10).value()) || behind(y, x, Fixed::from_ratio(13, 10).value())) return true;
        } else if (behind(x.moving ? x : y, x.moving ? y : x, one)) return true;
        return !predicts && a.length(a.sub(x.position, y.position)) >= reach;
    };

    // Copy pair observations on workers before the ordered quota/installation decisions. A
    // contact never reads a partially installed neighbor route to decide its initial role.
    contact_observations_.resize(state_.contacts.size());
    // A phase lambda captures at most two pointers: libstdc++ keeps only 16 bytes inside a std::function and allocates for more,
    // where the MSVC STL keeps 48; the rest travels in this context.
    struct PairContext { const LandContactSettings& settings; const decltype(meets)& collision_test; } pairs{settings, meets};
    auto observed = land_phase(executor, "land-member-proposals", tick_partition_count,
        [this, &pairs](std::size_t partition) {
        const auto range = partition_range(partition, state_.contacts.size());
        for (auto i = range.begin; i < range.end; ++i) {
            const auto& contact = state_.contacts[i]; auto& proposal = contact_observations_[i];
            proposal = {}; proposal.kind = contact.kind;
            const auto x = body_index(contact.first), y = body_index(contact.second);
            if (x == bodies_.size() || y == bodies_.size()) continue;
            const auto& a = bodies_[x]; const auto& b = bodies_[y];
            proposal.kind = a.moving && b.moving ? LandContactKind::moving_moving
                : a.moving || b.moving ? LandContactKind::moving_stopped : LandContactKind::stopped_stopped;
            Arithmetic arithmetic;
            // WLPA-97: a pair the sweep held in the latest step still meets, whatever the prediction says (the prediction stops
            // at the next path node, the step may turn the corner after it), so the row that owns the hold is kept.
            proposal.predicts = pairs.collision_test(arithmetic, a, b, pairs.settings, Prediction::recheck)
                || (!passes_through(a, b) && (pair_blocker_[x] == b.object || pair_blocker_[y] == a.object));
            proposal.score = arithmetic.length(arithmetic.sub(a.position, b.position));
            // LE-OCCUPY: a pad has no squad; its heading is its own fixed pose.
            const auto first_facing = a.pad ? a.facing : state_.squads[a.squad].facing;
            const auto second_facing = b.pad ? b.facing : state_.squads[b.squad].facing;
            proposal.same_direction = same_heading(first_facing, second_facing);
            proposal.first_behind = !ahead_of(a, b);
            proposal.maneuver = a.squad != b.squad && !proposal.same_direction;
            auto primary = x;
            if (proposal.kind == LandContactKind::moving_stopped) primary = a.moving ? y : x;
            else if (a.rank != b.rank) primary = a.rank > b.rank ? x : y;
            else if (a.pad || b.pad) primary = a.pad ? x : y; // equal class: the pad, which cannot act, is the primary
            else if (state_.squads[a.squad].has_formation && state_.squads[b.squad].has_formation) {
                const auto& as = state_.squads[a.squad]; const auto& bs = state_.squads[b.squad];
                if (as.formation_length != bs.formation_length) primary = as.formation_length > bs.formation_length ? x : y;
                else {
                    // Both actors were found in their squad rosters, so these first members exist.
                    // Preserve roster order independently of ascending discovery order; the explicit
                    // validity guard retains the first actor if a future roster adapter omits one.
                    const auto first_id = [this](std::size_t squad) {
                        return squad_members_[squad].empty() ? EntityId{}
                            : state_.members[squad_members_[squad].front()].object;
                    };
                    if (first_id(a.squad) && first_id(b.squad)) primary = first_id(a.squad) >= first_id(b.squad) ? x : y;
                }
            } else primary = a.maximum_speed <= b.maximum_speed ? x : y;
            proposal.primary = bodies_[primary].object;
            proposal.valid = arithmetic.valid;
        }
    });
    if (!observed) return observed;
    for (const auto& proposal : contact_observations_) if (!proposal.valid) return overflow();

    // The terrain footprint of a body: a container tests with its squad's common mask and widest soldier (the squad's own
    // route request); a generic member with its own.
    const auto terrain_mask = [&](const Body& body) {
        if (!body.container) return state_.members[body.member].mask;
        std::uint32_t mask = std::numeric_limits<std::uint32_t>::max();
        for (const auto index : squad_members_[body.squad]) mask &= state_.members[index].mask;
        return mask;
    };
    const auto terrain_width = [&](const Body& body) {
        return body.container ? state_.squads[body.squad].occupation_width : state_.members[body.member].profile.occupation_width;
    };
    const auto terrain_radius = [&](const Body& body) {
        if (!body.container) return state_.members[body.member].profile.radius;
        Fixed radius;
        for (const auto index : squad_members_[body.squad]) radius = std::max(radius, state_.members[index].profile.radius);
        return radius;
    };

    // WLPA-36/69: a lone object without a slot offset is its own container, but it trails the container through a turn and
    // can meet a closed cell that the container has already walked round. Its refused step is resolved from where the object
    // stands: a route from the container's position would leave the object at the corner for ever. A refusal sets the object's
    // speed to zero, so its next steps are short enough to be admitted and it creeps up to the closed cell between two
    // refusals. A terrain row therefore also counts it as held while closed ground lies between it and its container. Null
    // otherwise. Project choice: the original has no separate container to fall behind.
    const auto held_object = [&](const Body& body, const LandContact& row) -> const LandMovingMember* {
        if (!body.container || !body.single || squad_members_[body.squad].size() != 1) return nullptr;
        const auto& object = state_.members[body.holder];
        if (object.slot != Vec2{}) return nullptr;
        if (object.terrain_blocked) return &object;
        return row.kind == LandContactKind::terrain && !land_segment_admitted(grid, object.position,
            state_.squads[body.squad].position, object.profile.radius, object.mask, object.profile.occupation_width) ? &object : nullptr;
    };

    // Every leg of a contact route must be a step the movement admits (one segment test, #4840 B1). The planner's sight
    // lines run between cell centres, so a leg from an off-centre start, or to an off-centre end, can cut a blocked corner
    // that the centres' line does not: such a route first walks to its start cell's centre, or ends through its end cell's
    // centre. A route that still has a refused leg is no route; installed, it would hold its body for ever (C4). The legs are
    // tested from the request start with the profile that walks them from there (review #4840 F5, R2-1): a container steps
    // with its widest soldier's radius and the common mask (the request's own); a generic team's position is its leader
    // member's at every commit, and the leader walks with its own radius and mask. Other generic members walk their own legs
    // to the route nodes with their own profile, as before; a refused one gets its own terrain contact.
    const auto admissible_route = [&](LandPath& route, Fixed radius, std::uint32_t mask, std::uint32_t occupation_width) {
        auto& nodes = route.nodes;
        if (nodes.size() < 2) return false;
        const auto pitch = grid.terrain().spacing();
        const auto centre_of = [&](Vec2 point) -> std::optional<Vec2> {
            const auto cx = land_cell_of(point.x, pitch, grid.terrain().width());
            const auto cy = land_cell_of(point.y, pitch, grid.terrain().height());
            if (!cx || !cy) return std::nullopt;
            return Vec2{land_cell_centre(*cx, pitch), land_cell_centre(*cy, pitch)};
        };
        bool changed = false;
        if (!land_segment_admitted(grid, nodes[0], nodes[1], radius, mask, occupation_width)) {
            const auto centre = centre_of(nodes[0]);
            if (!centre || *centre == nodes[0] || *centre == nodes[1]) return false;
            nodes.insert(nodes.begin() + 1, *centre); changed = true;
        }
        if (nodes.size() > 2 && !land_segment_admitted(grid, nodes[nodes.size() - 2], nodes.back(), radius, mask, occupation_width)) {
            const auto centre = centre_of(nodes.back());
            if (!centre || *centre == nodes.back() || *centre == nodes[nodes.size() - 2]) return false;
            nodes.insert(nodes.end() - 1, *centre); changed = true;
        }
        for (std::size_t node = 1; node < nodes.size(); ++node)
            if (!land_segment_admitted(grid, nodes[node - 1], nodes[node], radius, mask, occupation_width)) return false;
        if (changed) {
            Arithmetic geo;
            Fixed total;
            for (std::size_t node = 1; node < nodes.size(); ++node)
                total = geo.add(total, geo.length(geo.sub(nodes[node], nodes[node - 1])));
            if (!geo.valid) return false;
            route.length = total;
        }
        return true;
    };

    // WHZ-51: two bodies whose squads are on different sides (both owned by non-neutral players of different teams).
    const auto hostile = [&](const Body& subject, const Body& other) {
        if (squad_sides.empty()) return false;
        const auto first = squad_sides[subject.squad], second = squad_sides[other.squad];
        return first >= 0 && second >= 0 && first != second;
    };
    // On Naboo a passing infantry team clears the stationary heavy walker,
    // even when the team's starting formation overlaps its clearance disc.
    const auto infantry_passing_walker = [&](const Body& mover, const Body& stopped) {
        return mover.container && !mover.single && mover.group == units::LandCollisionGroup::infantry
            && stopped.single && !stopped.moving && !hostile(mover, stopped)
            // No departure bearing yet. Only protect walkers whose start angle
            // can exclude a heading (the largest wrapped error is half a turn).
            && state_.members[stopped.holder].walker_needs_start_turn(Fixed::from_raw(Fixed::scale / 2), zero);
    };

    // LC-111: the crusher's present leg and the room to keep from it: half its width, the runner's own radius and 4 (fitted to the
    // captures). Empty when the crusher has no leg left.
    const auto crusher_lane = [&](const Body& prey, const Body& crusher) -> std::optional<LandFleeQuery> {
        const auto& walk = state_.squads[crusher.squad];
        const auto& path = walk.temporary_first ? walk.temporary_path : walk.path;
        const auto next = crusher.container ? (walk.temporary_first ? walk.temporary_next : walk.next_node)
            : (walk.temporary_first ? state_.members[crusher.member].temporary_next : state_.members[crusher.member].next_node);
        if (next >= path.nodes.size()) return std::nullopt;
        Arithmetic a;
        LandFleeQuery query;
        query.mask = terrain_mask(prey); query.from = prey.position;
        query.leg_start = crusher.position; query.leg_end = path.nodes[next];
        query.radius = hard_radius(a, prey); query.footprint = terrain_radius(prey);
        query.clearance = a.add(crusher.half_y, a.add(query.radius, Fixed::from_raw(4 * Fixed::scale)));
        return a.valid ? std::optional(query) : std::nullopt;
    };

    // WLPA-70/97: the two radius footprints can close even the neighbours of
    // the exempt start. Leave that overlap on a swept leg to an open centre
    // before the relaxed search. The rest of the graph keeps its hard cells.
    const auto leave_occupation = [&](LandPathRequest& request, const Body& body,
                                      const std::vector<std::uint32_t>& closed) {
        const auto pitch = grid.terrain().spacing();
        const auto columns = grid.terrain().width(), rows = grid.terrain().height();
        const auto sx = land_cell_of(request.start.x, pitch, columns);
        const auto sy = land_cell_of(request.start.y, pitch, rows);
        if (!sx || !sy) return;
        const auto footprint = land_footprint(request.radius, pitch);
        const auto occupied = [&](std::int64_t x, std::int64_t y) {
            return std::any_of(request.blocked_cells.begin(), request.blocked_cells.end(), [&](std::uint32_t cell) {
                const auto dx = cell % columns - x, dy = cell / columns - y;
                return dx >= footprint.low && dx <= footprint.high && dy >= footprint.low && dy <= footprint.high;
            });
        };
        if (!occupied(*sx, *sy)) return;
        // Two one-cell fringes plus the first free cell. Prefer the shortest
        // remaining trip through an exit, with row order breaking ties.
        constexpr std::int64_t span = 3;
        auto best = land_contact_no_gap;
        auto exit_point = request.start;
        for (auto y = std::max<std::int64_t>(0, *sy - span); y <= std::min<std::int64_t>(rows - 1, *sy + span); ++y) {
            for (auto x = std::max<std::int64_t>(0, *sx - span); x <= std::min<std::int64_t>(columns - 1, *sx + span); ++x) {
                if (occupied(x, y) || std::binary_search(closed.begin(), closed.end(),
                        static_cast<std::uint32_t>(y * columns + x))) continue;
                const Vec2 point{land_cell_centre(static_cast<std::uint32_t>(x), pitch),
                                 land_cell_centre(static_cast<std::uint32_t>(y), pitch)};
                Arithmetic geo;
                const auto leg = geo.sub(point, request.start);
                const auto squared = geo.dot(leg, leg);
                const auto cost = geo.add(geo.length(leg), geo.length(geo.sub(request.end, point)));
                if (!geo.valid || squared <= zero || cost >= best || point == request.end) continue;
                const auto obstructed = [&](const Body& peer) {
                    if (peer.squad == body.squad || peer.radius <= zero || passes_through(body, peer)) return false;
                    const auto off = geo.sub(peer.position, request.start);
                    return enters_disc(geo, off, leg, squared, geo.add(body.radius, peer.radius));
                };
                if (std::any_of(bodies_.begin(), bodies_.end(), obstructed) || !geo.valid
                    || !land_segment_admitted(grid, request.start, point, request.radius, request.mask,
                                              request.occupation_width)) continue;
                best = cost;
                exit_point = point;
            }
        }
        request.start = exit_point;
    };

    // LR3-13: graph construction and search are event work. Ordinary retained service has no search
    // allocations. A successful L4 search alone never installs or displaces a body.
    const auto path_around = [&](LandContact& c, std::size_t actor, std::size_t blocker) {
        const auto& body = bodies_[actor];
        auto& m = state_.members[body.holder];
        auto& squad = state_.squads[body.squad];
        c.route_actor = body.object; c.search_passes = 0;
        c.search_succeeded = false; c.installed = false;
        if (squad.path.nodes.empty()) { c.search = LandContactSearch::no_route; return false; }
        const auto pitch = grid.terrain().spacing();
        const auto columns = grid.terrain().width(), rows = grid.terrain().height();
        LandPathRequest request;
        request.entity = body.object; request.mask = m.mask;
        const auto* held = held_object(body, c);
        const auto origin = held ? held->position : squad.position;
        request.start = origin; request.end = squad.path.nodes.back();
        // A terrain recovery already failed to walk the shortcut. Keep its cell path on the retry.
        request.smooth = c.kind != LandContactKind::terrain;
        request.radius = m.profile.radius;
        request.occupation_width = squad.occupation_width;
        // The search widens to the whole squad: the common mask and the widest member (WLPA-70 project choice; a
        // container's own hard radius would shut it out of the corridors its soldiers use).
        for (const auto index : squad_members_[body.squad]) {
            request.mask &= state_.members[index].mask;
            request.radius = std::max(request.radius, state_.members[index].profile.radius);
        }
        // A vehicle's exact end can clear the parked box even when its cell is
        // inside the broad disc. On the relaxed pass use the centre raster for
        // that peer and let the continuous box sweep guard the final approach.
        const bool clear_end = blocker < body_count && clear_vehicle_approach(body, bodies_[blocker], request.end, request.end);
        // Hard counterpart cells versus soft other moving contacts. Rasterization uses only copied
        // committed occupations, never another worker's proposals or a zone-cache rebuild.
        for (const auto& occupation : grid.occupations()) {
            const auto index = member_index(occupation.object);
            if (index == state_.members.size() || state_.members[index].squad == body.squad) continue;
            const auto& other = state_.members[index];
            const bool blocking = blocker < body_count && (bodies_[blocker].container
                ? other.squad == bodies_[blocker].squad : index == bodies_[blocker].member);
            auto& cells = blocking && !clear_end ? request.blocked_cells : request.collision_cells;
            const auto footprint = land_footprint(other.profile.radius, pitch);
            const auto append_cells = [&](const auto& source) {
                for (const auto cell : source) {
                    const auto x = static_cast<std::int64_t>(cell % columns);
                    const auto y = static_cast<std::int64_t>(cell / columns);
                    // Bound iteration by the actual grid, even for a mod-authored footprint far
                    // larger than the map. Outside cells cannot contribute to this request.
                    const auto low_y = std::max<std::int64_t>(0, y + footprint.low);
                    const auto high_y = std::min<std::int64_t>(rows - 1, y + footprint.high);
                    const auto low_x = std::max<std::int64_t>(0, x + footprint.low);
                    const auto high_x = std::min<std::int64_t>(columns - 1, x + footprint.high);
                    for (auto row = low_y; row <= high_y; ++row)
                        for (auto col = low_x; col <= high_x; ++col)
                            cells.push_back(static_cast<std::uint32_t>(row * columns + col));
                }
            };
            append_cells(occupation.primary_cells); append_cells(occupation.secondary_cells);
        }
        // These are forbidden actor centres, already expanded by the actor radius. Ordinary blocked_cells are
        // physical occupations that the search expands by the moving footprint.
        std::vector<std::uint32_t> blocked_centres;
        // The planner searches around the blocker's whole body, not just its soldiers' cells (the pair sweep holds at the
        // summed box radii): every cell whose centre lies within the summed radii of the blocker is closed, which is where
        // a body centred on that cell would be held. The actor's own start cell stays open (the planner exempts it).
        const bool vehicle_retry = c.retry_failed && c.kind == LandContactKind::moving_stopped && blocker < body_count
            && body.container && body.moving && squad_members_[body.squad].size() == 1
            && !soft_group(body.group) && bodies_[blocker].container && !bodies_[blocker].moving
            && !soft_group(bodies_[blocker].group);
        // Keep other parked contacts clear after the first leg too. An idle
        // body has no active order: requiring active and stationary together
        // used to exclude every such neighbour from the relaxed search.
        for (auto index = std::size_t{}; blocker < body_count && index < body_count; ++index) {
            const auto& other = bodies_[index];
            if (index != blocker) {
                if (!vehicle_retry || other.moving || !other.container || other.terrain_only
                    || other.squad == body.squad || soft_group(other.group)) continue;
                const auto pair = std::pair{std::min(body.object, other.object), std::max(body.object, other.object)};
                const auto row = std::lower_bound(state_.contacts.begin(), state_.contacts.end(), pair,
                    [](const auto& entry, const auto& value) { return key(entry) < value; });
                if (row == state_.contacts.end() || key(*row) != pair || row->state == LandContactState::resolved) continue;
            }
            Arithmetic geo;
            const auto reach = geo.add(other.radius, body.radius);
            // LC-111: a walking squad goes round the whole leg a crusher is on, not round the place it is about to leave.
            const auto lane = index == blocker && scatters_from(other, body) ? crusher_lane(body, other) : std::nullopt;
            if (lane) {
                const auto leg = geo.sub(lane->leg_end, lane->leg_start);
                const auto length = geo.length(leg);
                if (!geo.valid || length == zero) { c.search = LandContactSearch::no_route; return false; }
                const Vec2 axis{geo.div(leg.x, length), geo.div(leg.y, length)};
                const auto gap = [&](Vec2 point) {
                    const auto offset = geo.sub(point, lane->leg_start);
                    const auto along = std::clamp(geo.dot(offset, axis), zero, length);
                    return geo.length(geo.sub(offset, geo.mul(axis, along)));
                };
                const auto edge = [&](Fixed a, Fixed b, std::uint32_t limit, bool high) {
                    const auto line = high ? geo.add(std::max(a, b), lane->clearance) : geo.sub(std::min(a, b), lane->clearance);
                    return std::clamp<std::int64_t>(geo.div(line, pitch).ceil_to_integer() - (high ? 0 : 1), 0,
                        static_cast<std::int64_t>(limit) - 1);
                };
                const auto low_x = edge(lane->leg_start.x, lane->leg_end.x, columns, false), high_x = edge(lane->leg_start.x, lane->leg_end.x, columns, true);
                const auto low_y = edge(lane->leg_start.y, lane->leg_end.y, rows, false), high_y = edge(lane->leg_start.y, lane->leg_end.y, rows, true);
                for (auto row = low_y; row <= high_y; ++row) for (auto col = low_x; col <= high_x; ++col)
                    if (gap({Fixed::from_raw(col * pitch.raw()), Fixed::from_raw(row * pitch.raw())}) < lane->clearance)
                        blocked_centres.push_back(static_cast<std::uint32_t>(row * columns + col));
                if (gap(request.end) < lane->clearance) {
                    // The order ends in the lane: wait beside it and take the order up again afterwards.
                    auto aim = *lane;
                    aim.from = request.end; aim.radius = body.radius;
                    const auto place = land_find_flee_position(grid, aim);
                    if (place.status != LandPlacementStatus::adjusted) { c.search = LandContactSearch::no_route; return false; }
                    request.end = place.position;
                }
                if (gap(request.start) < lane->clearance) {
                    // Inside the lane every neighbouring cell is closed: step out first, forward and to the nearer side.
                    const auto offset = geo.sub(request.start, lane->leg_start);
                    const auto lateral = geo.sub(geo.mul(offset.y, axis.x), geo.mul(offset.x, axis.y));
                    const auto heading = math::sin_cos_turn(body.facing);
                    bool out = false;
                    for (const bool left : {lateral > zero, lateral <= zero}) {
                        const auto shift = geo.add(geo.sub(lane->clearance, left ? lateral : geo.sub(zero, lateral)), one);
                        const auto along = geo.add(geo.mul(heading.cosine, axis.x), geo.mul(heading.sine, axis.y));
                        const auto forward = geo.mul(geo.mul(axis, along), shift);
                        const auto aside = geo.mul(Vec2{geo.sub(zero, axis.y), axis.x}, left ? shift : geo.sub(zero, shift));
                        const auto point = geo.add(request.start, geo.add(forward, aside));
                        if (!geo.valid) break;
                        if (gap(point) < lane->clearance
                            || !land_segment_admitted(grid, request.start, point, request.radius, request.mask, request.occupation_width)) continue;
                        request.start = point; out = true;
                        break;
                    }
                    if (!out) { c.search = LandContactSearch::no_route; return false; }
                }
                if (!geo.valid) { c.search = LandContactSearch::no_route; return false; }
            }
            const auto cx = land_cell_of(other.position.x, pitch, columns), cy = land_cell_of(other.position.y, pitch, rows);
            if (!geo.valid) { c.search = LandContactSearch::no_route; return false; }
            if (!lane && cx && cy) {
                // Another parked contact closes no cell that is as far from it as the destination's own. The order may end nearer
                // to it than the summed radii, and only the blocker's cells decide below whether the destination is taken.
                auto closes = reach;
                const auto goal_x = land_cell_of(request.end.x, pitch, columns), goal_y = land_cell_of(request.end.y, pitch, rows);
                if (index != blocker && goal_x && goal_y)
                    closes = std::min(closes, geo.length(geo.sub(
                        Vec2{land_cell_centre(*goal_x, pitch), land_cell_centre(*goal_y, pitch)}, other.position)));
                const auto span = geo.div(closes, pitch).ceil_to_integer() + 1;
                for (auto row = std::max<std::int64_t>(0, static_cast<std::int64_t>(*cy) - span);
                    row <= std::min<std::int64_t>(rows - 1, static_cast<std::int64_t>(*cy) + span); ++row)
                    for (auto col = std::max<std::int64_t>(0, static_cast<std::int64_t>(*cx) - span);
                        col <= std::min<std::int64_t>(columns - 1, static_cast<std::int64_t>(*cx) + span); ++col) {
                        if (index == blocker && clear_end && goal_x && goal_y && col == *goal_x && row == *goal_y) continue;
                        const Vec2 centre{Fixed::from_raw(col * pitch.raw()), Fixed::from_raw(row * pitch.raw())};
                        if (geo.length(geo.sub(centre, other.position)) < closes)
                            blocked_centres.push_back(static_cast<std::uint32_t>(row * columns + col));
                    }
                if (!geo.valid) { c.search = LandContactSearch::no_route; return false; }
            }
        }
        // A cell centre can clear an idle body even when the approach from the actor's
        // exact position clips it. On a stalled retry keep the cell path and exclude
        // first steps that the pair sweep would immediately veto.
        if (c.retry_failed && c.kind == LandContactKind::moving_stopped && blocker < body_count
            && body.container && !bodies_[blocker].moving) {
            request.smooth = false;
            const auto sx = land_cell_of(request.start.x, pitch, columns);
            const auto sy = land_cell_of(request.start.y, pitch, rows);
            if (sx && sy) {
                Arithmetic geo;
                const auto& other = bodies_[blocker];
                const auto reach = geo.add(body.radius, other.radius);
                const auto off = geo.sub(other.position, request.start);
                const auto gap = geo.length(off);
                for (std::int64_t y = static_cast<std::int64_t>(*sy) - 1; y <= *sy + 1; ++y)
                    for (std::int64_t x = static_cast<std::int64_t>(*sx) - 1; x <= *sx + 1; ++x) {
                        if (x < 0 || y < 0 || x >= columns || y >= rows || (x == *sx && y == *sy)) continue;
                        const Vec2 centre{Fixed::from_raw(x * pitch.raw()), Fixed::from_raw(y * pitch.raw())};
                        const auto leg = geo.sub(centre, request.start);
                        const auto along = geo.dot(leg, leg);
                        const auto projection = geo.dot(off, leg);
                        if (along <= zero || projection <= zero) continue;
                        const auto t = std::min(one, geo.div(projection, along));
                        if (geo.length(geo.sub(off, geo.mul(leg, t))) < std::min(gap, reach))
                            blocked_centres.push_back(static_cast<std::uint32_t>(y * columns + x));
                    }
                if (!geo.valid) { c.search = LandContactSearch::no_route; return false; }
            }
        }
        // Each body adds its own ascending run. The search looks a cell up in the whole list, which must be sorted for that.
        std::sort(blocked_centres.begin(), blocked_centres.end());
        // If the counterpart currently occupies the base destination, escape to its side and then
        // resume the retained base tracker. Do not claim that reaching this temporary endpoint reaches
        // the blocked base order. Geometry follows the alternative cell planner, not retail graph pins.
        if (blocker < body_count && !scatters_from(bodies_[blocker], body)) {
            const auto goal_x = land_cell_of(request.end.x, pitch, columns);
            const auto goal_y = land_cell_of(request.end.y, pitch, rows);
            const auto goal = goal_x && goal_y ? *goal_y * columns + *goal_x : std::numeric_limits<std::uint32_t>::max();
            if (std::find(request.blocked_cells.begin(), request.blocked_cells.end(), goal) != request.blocked_cells.end()
                || std::binary_search(blocked_centres.begin(), blocked_centres.end(), goal)) {
                // An idle blocker on the destination is not walked round (the base order would only return to the same goal
                // and circle it): the search fails so that the push runs. A moving blocker gets a side goal.
                if (!bodies_[blocker].moving) { c.search = LandContactSearch::no_route; return false; }
                Arithmetic arithmetic;
                const auto axis = math::sin_cos_turn(body.facing);
                const auto clearance = arithmetic.add(pitch, arithmetic.add(request.radius, bodies_[blocker].radius));
                request.end = arithmetic.add(bodies_[blocker].position,
                    arithmetic.mul({arithmetic.sub(zero, axis.sine), axis.cosine}, clearance));
                if (!arithmetic.valid) { c.search = LandContactSearch::no_route; return false; }
            }
        }
        // The lock and route-ownership admission is known before any search: a route this squad could not install costs no
        // quota and no search (#4840 liveness, B2; a refused retry used to charge a full graph every 30 visits).
        const auto peer = blocker < body_count ? bodies_[blocker].object : body.object;
        bool lock_admitted = m.path_around_admitted;
        if (c.route == LandContactRoute::escape_aligned) lock_admitted &= m.escape_aligned_admitted;
        if (c.route == LandContactRoute::escape_opposed) lock_admitted &= m.escape_opposed_admitted;
        for (const auto index : squad_members_[body.squad])
            lock_admitted &= state_.members[index].collision_lock == 0 || state_.members[index].collision_lock == peer;
        if (!lock_admitted || (squad.temporary_first
            && (squad.temporary_first != c.first || squad.temporary_second != c.second))) {
            c.search = LandContactSearch::install_rejected; return false;
        }
        // LR3-02/03: charge the entire alternative planner graph, once per attempted pass,
        // before the zero-speed gate. This is a cell graph, not retail visibility-node units.
        const auto nodes = static_cast<std::uint64_t>(grid.cells().size());
        const auto charge = [&] {
            const auto room = std::numeric_limits<std::uint64_t>::max() - state_.contact_complexity;
            state_.contact_complexity += std::min(nodes, room);
            c.charged_nodes += std::min(nodes, std::numeric_limits<std::uint64_t>::max() - c.charged_nodes);
            ++c.search_passes;
        };
        if (!contact_arena_) contact_arena_ = std::make_unique<LandPathArena>();
        LandPath route;
        // Try the wider clearance first, as it keeps a route away from a stopped vehicle when space allows.
        // On the relaxed pass a centre may approach to exactly the summed radii; dynamic occupations stay hard.
        const auto physical_cells = request.blocked_cells.size();
        request.blocked_cells.insert(request.blocked_cells.end(), blocked_centres.begin(), blocked_centres.end());
        for (int pass = 0; pass < 2; ++pass) {
            if (pass != 0) request.blocked_cells.resize(physical_cells);
            charge();
            if (body.maximum_speed <= zero || (!squad.generic_team && squad.speed_limit() <= zero)) continue;
            request.allow_collision_edges = pass != 0;
            if (pass && vehicle_retry && request.start == origin) leave_occupation(request, body, blocked_centres);
            // Only the start cell is exempt from the blocked centres. If the
            // team starts inside that ring it can have no legal first cell.
            // On the relaxed attempt, walk outwards to start the detour.
            if (pass && blocker < body_count && infantry_passing_walker(body, bodies_[blocker])) {
                Arithmetic geo;
                const auto& other = bodies_[blocker];
                const auto offset = geo.sub(body.position, other.position);
                const auto gap = geo.length(offset);
                const auto reach = geo.add(body.radius, other.radius);
                if (gap > zero && gap < reach) {
                    const auto scale = geo.div(geo.add(reach, pitch), gap);
                    const auto start = geo.add(other.position, geo.mul(offset, scale));
                    if (geo.valid && land_segment_admitted(grid, request.start, start, request.radius, request.mask,
                            request.occupation_width))
                        request.start = start;
                }
            }
            route = LandPathService::plan(grid, *contact_arena_, request, nullptr, blocked_centres);
            if (route.status == LandPathStatus::found && route.nodes.size() > 1) break;
        }
        if (route.status != LandPathStatus::found || route.nodes.size() <= 1) {
            c.search = LandContactSearch::no_route; return false;
        }
        if (request.start != origin) {
            Arithmetic geo;
            route.length = geo.add(route.length, geo.length(geo.sub(request.start, origin)));
            if (!geo.valid) { c.search = LandContactSearch::no_route; return false; }
            route.nodes.insert(route.nodes.begin(), origin);
        }
        // A deadlock escape is the only way out for a hard pair stopped nose to nose. The cell planner exempts the actor's
        // start cell, so a blocker standing in the same cell can leave the cell behind it open and the planned first leg runs
        // straight through the blocker, which the pair sweep holds for ever. When the first leg passes closer than the summed
        // radii, step sideways first (one pitch plus the summed radii, as the blocked-destination case above clears), to the
        // left of the actor's facing or else the right. The step and both legs around it must be on ground the actor admits
        // and clear of the blocker, or the search fails (and the escape retries). Project choice: retail adds no such node
        // (it plans around the blocker's box); applies to generic teams too.
        if ((c.route == LandContactRoute::escape_aligned || c.route == LandContactRoute::escape_opposed) && blocker < body_count) {
            Arithmetic geo;
            const auto& other = bodies_[blocker];
            const auto reach = geo.add(body.radius, other.radius);
            const auto segment_gap = [&](Vec2 from, Vec2 to) {
                const auto leg = geo.sub(to, from);
                const auto off = geo.sub(other.position, from);
                const auto along = geo.dot(leg, leg);
                const auto t = along > zero ? std::clamp(geo.div(geo.dot(off, leg), along), zero, one) : zero;
                return geo.length(geo.sub(off, geo.mul(leg, t)));
            };
            // Each leg must be a step the movement admits (one segment test, C4): a weaker point test would place a leg the
            // next step refuses, and the escape would hold for ever.
            const auto leg_open = [&](Vec2 from, Vec2 to) {
                return land_segment_admitted(grid, from, to, request.radius, request.mask, request.occupation_width);
            };
            if (geo.valid && segment_gap(route.nodes[0], route.nodes[1]) < reach) {
                const auto axis = math::sin_cos_turn(body.facing);
                const auto clearance = geo.add(pitch, reach);
                const Vec2 left{geo.sub(zero, axis.sine), axis.cosine}, right{axis.sine, geo.sub(zero, axis.cosine)};
                bool placed = false;
                for (const auto& direction : {left, right}) {
                    const auto step = geo.add(route.nodes[0], geo.mul(direction, clearance));
                    if (!geo.valid || !leg_open(route.nodes[0], step) || !leg_open(step, route.nodes[1])
                        || segment_gap(step, route.nodes[1]) < reach) continue;
                    route.nodes.insert(route.nodes.begin() + 1, step);
                    Fixed total;
                    for (std::size_t node = 1; node < route.nodes.size(); ++node)
                        total = geo.add(total, geo.length(geo.sub(route.nodes[node], route.nodes[node - 1])));
                    if (geo.valid) route.length = total;
                    placed = true;
                    break;
                }
                if (!placed || !geo.valid) { c.search = LandContactSearch::no_route; return false; }
            }
        }
        {
            const auto& walker = squad.generic_team ? state_.members[squad_members_[body.squad].front()] : m;
            const auto leg_radius = squad.generic_team ? walker.profile.radius : request.radius;
            const auto leg_mask = squad.generic_team ? walker.mask : request.mask;
            const auto leg_width = squad.generic_team ? walker.profile.occupation_width : request.occupation_width;
            if (!admissible_route(route, leg_radius, leg_mask, leg_width)) { c.search = LandContactSearch::no_route; return false; }
        }
        c.search_succeeded = true; c.search = LandContactSearch::found;
        squad.position = origin; // the container of a held object returns to it and both walk the new route
        squad.temporary_path = std::move(route); squad.temporary_next = 1;
        squad.temporary_first = c.first; squad.temporary_second = c.second;
        if (squad.generic_team) for (const auto index : squad_members_[body.squad]) state_.members[index].temporary_next = 1;
        if (squad.order == LandMoveOrder::yielded) squad.order = LandMoveOrder::recovering;
        for (const auto index : squad_members_[body.squad]) state_.members[index].collision_lock = peer;
        c.search = LandContactSearch::installed; c.installed = true; c.retry_remaining = land_contact_retry_visits;
        return true;
    };

    // WLPA-57: the mover's move ends on the stopped body when the destination is still ahead of the mover (signed distance
    // along its facing at least -0.1) and a square at the destination, with half side the mover's larger box extent, intersects
    // the stopped body's oriented box. Only the contact's peer is tested (retail tests every stopped body near the destination).
    const auto ends_on = [&](const Body& mover, const Body& stopped) {
        const auto& s = state_.squads[mover.squad];
        const auto& path = s.temporary_first ? s.temporary_path : s.path;
        if (path.nodes.empty()) return false;
        Arithmetic a;
        const auto end = path.nodes.back();
        const auto axis = math::sin_cos_turn(mover.facing);
        const auto ahead = a.add(a.mul(a.sub(end.x, mover.position.x), axis.cosine), a.mul(a.sub(end.y, mover.position.y), axis.sine));
        if (!a.valid || ahead < Fixed::from_ratio(-1, 10).value()) return false;
        Body probe = mover;
        probe.position = end;
        probe.half_x = probe.half_y = std::max(mover.half_x, mover.half_y);
        return box_overlap(probe, stopped) > zero;
    };
    // WLPA-57: cut the move short only if there is a clear stopping place on the remaining path.
    // A vehicle against infantry or a bike may not truncate; neither may a mover that already walks a contact route.
    const auto truncate = [&](std::size_t mover_index, std::size_t stopped_index, const LandContact& self) {
        const auto& mover = bodies_[mover_index]; const auto& stopped = bodies_[stopped_index];
        auto& s = state_.squads[mover.squad];
        if (s.generic_team || s.temporary_first != 0 || !order_active(s.order) || s.next_node >= s.path.nodes.size()) return false;
        // A mover that holds a moving/moving contact is refused.
        for (const auto& other : state_.contacts) {
            if (&other == &self || other.state == LandContactState::resolved
                || (other.first != mover.object && other.second != mover.object)) continue;
            if (other.kind == LandContactKind::moving_moving) return false;
        }
        const bool vehicle = mover.group >= units::LandCollisionGroup::vehicle;
        if (vehicle && (stopped.group == units::LandCollisionGroup::infantry || stopped.group == units::LandCollisionGroup::bike)) return false;
        Arithmetic a;
        if (vehicle && stopped.group >= units::LandCollisionGroup::vehicle) {
            // WLPA-57: sample from the destination, carrying the five-unit
            // spacing across corners. Extend the box five units fore and aft.
            constexpr auto stride = Fixed::from_raw(5 * Fixed::scale);
            auto probe = mover;
            probe.half_x = a.add(probe.half_x, stride);
            Fixed back{};
            for (auto node = s.path.nodes.size(); node > s.next_node;) {
                --node;
                const auto end = s.path.nodes[node];
                const auto start = node == s.next_node ? s.position : s.path.nodes[node - 1];
                const auto leg = a.sub(end, start);
                const auto length = a.length(leg);
                if (!a.valid) return false;
                if (length == zero) continue;
                const auto heading = math::atan2_turn(leg.y, leg.x);
                if (!heading) return false;
                probe.facing = heading.value();
                const Vec2 direction{a.div(leg.x, length), a.div(leg.y, length)};
                for (; back <= length; back = a.add(back, stride)) {
                    probe.position = a.sub(end, a.mul(direction, back));
                    if (!a.valid) return false;
                    const auto covers = [&](const Body& other) {
                        if (other.moving || other.squad == mover.squad || other.terrain_only || passes_through(mover, other)) return false;
                        const auto span = a.add(a.add(probe.half_x, probe.half_y), a.add(other.half_x, other.half_y));
                        const auto offset = a.sub(other.position, probe.position);
                        return a.valid && offset.x < span && offset.x.raw() > -span.raw()
                            && offset.y < span && offset.y.raw() > -span.raw() && box_overlap(probe, other) > zero;
                    };
                    const bool taken = std::any_of(bodies_.begin(), bodies_.end(), covers);
                    if (!a.valid) return false;
                    if (taken) continue;
                    if (probe.position == s.path.nodes.back()) return false;
                    s.path.nodes.resize(node);
                    s.path.nodes.push_back(probe.position);
                    return true;
                }
                back = a.sub(back, length);
            }
            return false; // no clear stop on the remaining route: try going round, then pushing
        }
        const auto reach = a.add(mover.radius, stopped.radius);
        const auto step = Fixed::from_raw(std::max<std::int64_t>(1, grid.terrain().spacing().raw() / 2));
        Vec2 cursor = s.position;
        if (a.length(a.sub(cursor, stopped.position)) < reach) {
            // WLPA-44/57: a permitted truncation still needs somewhere to stop. If two
            // friendly formations already overlapped at departure, stopping here would
            // immediately send the mover back out on an idle push (WLPA-95). Let the
            // path-around and push stages clear the order instead (#13504).
            if (s.next_node == 1 && mover.container && stopped.container && !stopped.pad
                && squad_members_[mover.squad].size() > 1 && squad_members_[stopped.squad].size() > 1
                && soft_group(mover.group) && soft_group(stopped.group) && !hostile(mover, stopped)
                && box_overlap(mover, stopped) > settings.stopped_overlap) {
                auto start = mover;
                start.position = s.path.nodes.front();
                if (box_overlap(start, stopped) > settings.stopped_overlap) return false;
            }
            // Already touching: the move ends where the mover stands.
            s.path.nodes.resize(s.next_node);
            s.path.nodes.push_back(s.position);
            return a.valid;
        }
        for (auto node = s.next_node; node < s.path.nodes.size(); ++node) {
            const auto leg = a.sub(s.path.nodes[node], cursor);
            const auto length = a.length(leg);
            if (!a.valid) return false;
            const auto samples = std::max<std::int64_t>(1, a.div(length, step).ceil_to_integer());
            Vec2 safe = cursor;
            for (std::int64_t sample = 1; sample <= samples; ++sample) {
                const auto point = a.add(cursor, a.mul(leg, Fixed::from_ratio(sample, samples).value()));
                if (!a.valid) return false;
                if (a.length(a.sub(point, stopped.position)) < reach) {
                    s.path.nodes.resize(node);
                    s.path.nodes.push_back(safe);
                    return true;
                }
                safe = point;
            }
            cursor = s.path.nodes[node];
        }
        return false;
    };
    // WLPA-25: the nearest-open search asks about the spot alone, never about the way to it. It refuses a spot that any other body
    // on the ground covers, standing or walking, of any class and side (only the pushed body is left out): within the pushed
    // body's hard radius and padding plus the other box's extent toward the spot. It also refuses a spot on the way ahead of a
    // mover that already meets the pushed body.
    // The last test, held_on_the_way, accounts for the remake's swept pair veto. A place beyond
    // a third body can be open even when the pushed body cannot take the first step towards it.
    struct PushLane { std::vector<Vec2> nodes; Fixed reach; };
    struct PushFilter final : LandPlacementFilter {
        const LandMovement& movement;
        const Body& pushed; const Body& pusher;
        Fixed room; // the pushed body's hard radius and padding
        std::span<const PushLane> lanes;
        const LandOccupancy& grid;
        const LandPlacementQuery& query;
        Vec2 normal;
        mutable std::optional<Vec2> corner;
        PushFilter(const LandMovement& all, const Body& moves, const Body& from, Fixed padded, std::span<const PushLane> walks,
                   const LandOccupancy& field, const LandPlacementQuery& search, Vec2 lateral)
            : movement(all), pushed(moves), pusher(from), room(padded), lanes(walks), grid(field), query(search), normal(lateral) {}
        [[nodiscard]] static bool covers(const Body& other, Vec2 at, Fixed room) {
            Arithmetic a;
            const auto offset = a.sub(other.position, at);
            const auto bound = a.add(room, std::max(other.half_x, other.half_y));
            const auto low = a.sub(zero, bound);
            if (a.valid && (offset.x > bound || offset.x < low || offset.y > bound || offset.y < low)) return false;
            const auto length = a.length(offset);
            auto share = one; // the squared cosine between the other body's facing and the line to the spot
            if (length > zero) {
                const auto axis = math::sin_cos_turn(other.facing);
                const auto along = a.div(a.dot(offset, {axis.cosine, axis.sine}), length);
                share = std::min(one, a.mul(along, along));
            }
            const auto extent = a.add(a.mul(share, other.half_x), a.mul(a.sub(one, share), other.half_y));
            return length <= a.add(room, extent) || !a.valid;
        }
        [[nodiscard]] bool held_on_the_way(Vec2 from, Vec2 at) const {
            for (const auto& other : movement.bodies_) {
                if (&other == &pushed || other.moving || other.radius <= zero || movement.passes_through(pushed, other)
                    // The sweep does not hold a soft body at a standing soft one.
                    || (movement.straggler_repulsion_ && !other.pad && soft_group(pushed.group) && soft_group(other.group))) continue;
                Arithmetic a;
                const auto reach = a.add(pushed.radius, other.radius);
                const auto offset = a.sub(from, other.position), leg = a.sub(at, from);
                const auto along = a.dot(offset, leg), length = a.dot(leg, leg);
                // An overlap may only open on the way. The push checks what it gains on the pusher.
                const bool inside = a.length(offset) < reach;
                if (&other == &pusher || (inside && !soft_group(pushed.group))) {
                    if (!a.valid || (inside && along <= zero)) return true;
                    continue;
                }
                const auto t = length > zero ? std::clamp(a.div(a.sub(zero, along), length), zero, one) : zero;
                const auto closest = a.length(a.add(offset, a.mul(leg, t)));
                if (!a.valid || (inside ? along <= zero || a.length(a.sub(at, other.position)) < reach : closest < reach)) return true;
            }
            return false;
        }
        [[nodiscard]] bool turn_at(Vec2 via, Vec2 at) const {
            if (via == pushed.position || via == at
                || held_on_the_way(pushed.position, via) || held_on_the_way(via, at)
                || !land_segment_admitted(grid, pushed.position, via, query.footprint, query.mask, query.occupation_width)
                || !land_segment_admitted(grid, via, at, query.footprint, query.mask, query.occupation_width)) return false;
            corner = via;
            return true;
        }
        // WLPA-57: a parked neighbour can cover the diagonal to an open spot.
        // Leave the lane first, then walk parallel to it to the same spot.
        [[nodiscard]] bool can_turn(Vec2 at) const {
            Arithmetic a;
            const auto leg = a.sub(at, pushed.position);
            const auto via = a.add(pushed.position, a.mul(normal, a.dot(leg, normal)));
            return a.valid && turn_at(via, at);
        }
        // A wall across the outward bearing can leave a tangential landing. Turning
        // the whole squad onto that line while the boxes overlap swings the back
        // row through its neighbour. Where a grid-axis leg can separate them before
        // that turn, take it and keep the original landing as the final waypoint.
        void separate_before_turn(Vec2 at, Fixed threshold) const {
            Arithmetic a;
            const auto offset = a.sub(pushed.position, pusher.position);
            const auto leg = a.sub(at, pushed.position);
            const auto x = a.mul(offset.x, leg.x), y = a.mul(offset.y, leg.y);
            if (!a.valid || std::min(x, y) >= zero || std::max(x, y) <= zero) return;
            const auto gap = a.length(offset);
            if (!a.valid || gap == zero) return;
            const auto outward = a.add(pushed.position, a.mul(offset, a.div(a.length(leg), gap)));
            if (!a.valid || land_segment_admitted(grid, pushed.position, outward, query.footprint, query.mask, query.occupation_width)) return;
            auto turned = pushed;
            turned.position = x > y ? Vec2{at.x, pushed.position.y} : Vec2{pushed.position.x, at.y};
            const auto first = a.sub(turned.position, pushed.position);
            const auto heading = math::atan2_turn(first.y, first.x);
            if (!a.valid || !heading) return;
            turned.facing = heading.value();
            if (box_overlap(turned, pusher) > threshold) return;
            const auto second = a.sub(at, turned.position);
            const auto next = math::atan2_turn(second.y, second.x);
            if (!a.valid || !next) return;
            turned.facing = next.value();
            if (box_overlap(turned, pusher) <= threshold) static_cast<void>(turn_at(turned.position, at));
        }
        [[nodiscard]] static bool on_lane(const PushLane& lane, Vec2 at) {
            for (std::size_t node = 1; node < lane.nodes.size(); ++node) {
                Arithmetic a;
                const auto leg = a.sub(lane.nodes[node], lane.nodes[node - 1]), offset = a.sub(at, lane.nodes[node - 1]);
                const auto length = a.dot(leg, leg);
                const auto t = length > zero ? std::clamp(a.div(a.dot(offset, leg), length), zero, one) : zero;
                if (a.length(a.sub(offset, a.mul(leg, t))) <= lane.reach || !a.valid) return true;
            }
            return false;
        }
        [[nodiscard]] bool rejects(Vec2 at) const override {
            if (std::any_of(lanes.begin(), lanes.end(), [at](const PushLane& lane) { return on_lane(lane, at); })) return true;
            for (const auto& other : movement.bodies_)
                if (&other != &pushed && other.radius > zero && !movement.airborne(other) && covers(other, at, room)) return true;
            corner.reset();
            if (pusher.moving) return at != pushed.position && held_on_the_way(pushed.position, at) && !can_turn(at);
            return !pushed.single && soft_group(pushed.group) && held_on_the_way(pushed.position, at);
        }
    };
    struct PushRoute { const LandPath& path; std::size_t next; };
    const auto route_for_push = [this](const Body& body) {
        const auto& s = state_.squads[body.squad];
        const auto next = body.container ? (s.temporary_first ? s.temporary_next : s.next_node)
            : (s.temporary_first ? state_.members[body.member].temporary_next : state_.members[body.member].next_node);
        return PushRoute{s.temporary_first ? s.temporary_path : s.path, next};
    };
    // WLPA-57: the walker may still be turning or stand off the line of the leg.
    const auto leg_heading = [&](Arithmetic& a, const Body& body) {
        auto [path, next] = route_for_push(body);
        for (; next < path.nodes.size(); ++next) {
            const auto leg = a.sub(path.nodes[next], next == 0 ? body.position : path.nodes[next - 1]);
            if (leg == Vec2{}) continue;
            if (const auto heading = math::atan2_turn(leg.y, leg.x)) return heading.value();
        }
        return body.facing;
    };
    // The way ahead of a walking body, kept clear by its half width plus `clearance`: what is left of its route, as far as it gets
    // at full speed in the prediction time plus four seconds, at most twice that time, and at least the minimum prediction
    // distance. A body that stands, as after a failed push, has no way ahead: only its own place counts, and its half width grows
    // to its larger half extent with up to a quarter turn left to its next heading.
    const auto way_ahead = [&](Arithmetic& a, const Body& body, const Fixed clearance) {
        std::vector<Vec2> nodes{body.position};
        if (body.speed <= zero) {
            auto half = body.half_y;
            const auto left = math::wrap_turn(a.sub(leg_heading(a, body), body.facing));
            const auto share = std::min(one, a.mul(left < zero ? a.sub(zero, left) : left, Fixed::from_raw(4 * Fixed::scale)));
            half = a.add(half, a.mul(share, a.sub(std::max(body.half_x, body.half_y), half)));
            nodes.push_back(body.position);
            return PushLane{std::move(nodes), a.add(half, clearance)};
        }
        auto [path, next] = route_for_push(body);
        const auto profile = push_profile(body);
        const auto interval = profile.seconds > zero ? profile.seconds : settings.prediction_seconds;
        const auto seconds = a.add(interval, std::min(interval, Fixed::from_raw(4 * Fixed::scale)));
        const auto minimum = profile.minimum_distance > zero ? profile.minimum_distance : settings.minimum_prediction_distance;
        auto left = std::max(minimum, a.mul(body.maximum_speed, seconds));
        for (; next < path.nodes.size() && left > zero && a.valid; ++next) {
            const auto leg = a.sub(path.nodes[next], nodes.back());
            const auto length = a.length(leg);
            if (length > left) { nodes.push_back(a.add(nodes.back(), a.mul(leg, a.div(left, length)))); break; }
            nodes.push_back(path.nodes[next]);
            left = a.sub(left, length);
        }
        if (nodes.size() == 1) nodes.push_back(nodes.front());
        return PushLane{std::move(nodes), a.add(body.half_y, clearance)};
    };
    // WLPA-57: send the idle container to a nearby open spot. The original looks around the body itself. Between two idle
    // bodies it starts straight away from the other one and goes on for half a turn (infantry) or 135 degrees. A lighter vehicle
    // that already faces away from a heavier one starts from its own facing. Before a walking body it starts 45 degrees off that
    // body's heading and goes on for 45 degrees: outwards for a body on the left, towards the heading for one on the right.
    // The remaining angles use a short fixed distance. A body whose own place is clear already stays.
    const auto push = [&](LandContact& c, std::size_t pushed_index, std::size_t other_index) {
        const auto& pushed = bodies_[pushed_index]; const auto& other = bodies_[other_index];
        auto& squad = state_.squads[pushed.squad];
        c.search_succeeded = false; c.installed = false;
        if (!pushed.container || squad.generic_team || builder_locked(pushed.squad)
            || order_active(squad.order) || squad.order == LandMoveOrder::yielded
            || squad.temporary_first != 0 || pushed.maximum_speed <= zero) { c.search = LandContactSearch::no_route; return false; }
        Arithmetic a;
        auto direction = a.sub(pushed.position, other.position);
        if (!other.moving && direction == Vec2{}) {
            const auto axis = math::sin_cos_turn(other.facing);
            direction = {axis.cosine, axis.sine};
        }
        LandPlacementQuery query;
        query.mask = terrain_mask(pushed); query.from = pushed.position; query.desired = pushed.position;
        const auto hard = hard_radius(a, pushed);
        query.radius = hard; query.occupation_width = terrain_width(pushed); query.footprint = terrain_radius(pushed);
        contact_zones_.prepare(grid, std::span{&query.mask, 1}, query.occupation_width);
        query.zones = contact_zones_.find(query.mask, query.occupation_width);
        // WLPA-24/25: the pushed body's hard radius, and a quarter of 20 times its type's formation spacing: a team reads its
        // container type, not its soldiers; a single object's own is its member gap.
        const auto spacing = pushed.single ? state_.members[pushed.holder].gap
            : team_gaps.empty() ? Fixed{} : team_gaps[pushed.squad];
        const auto room = a.add(hard, Fixed::from_raw(spacing.raw() / 4));
        // The movers that already meet the pushed body, each along its way ahead; 4 is the original's code margin.
        std::vector<PushLane> lanes;
        for (const auto& row : state_.contacts) {
            if (row.kind != LandContactKind::moving_stopped || row.state == LandContactState::resolved
                || (row.first != pushed.object && row.second != pushed.object)) continue;
            const auto at = body_index(row.first == pushed.object ? row.second : row.first);
            if (at == body_count || !bodies_[at].moving) continue;
            const auto& walker = bodies_[at];
            auto lane = way_ahead(a, walker, a.add(hard, Fixed::from_raw(4 * Fixed::scale)));
            // WLPA-25/57: the active walker does not take a sweep veto against an idle
            // soft peer when both repel. Keep the predicted half width for that pair.
            // A hard pair still needs room for the broad vehicle's swept disc.
            const bool repels = straggler_repulsion_ && walker.active && soft_group(walker.group) && soft_group(pushed.group);
            if (walker.speed > zero && !repels) lane.reach = std::max(lane.reach, a.add(pushed.radius, walker.radius));
            lanes.push_back(std::move(lane));
            // WLPA-97: if the sweep actually refused a step, a clear standing place must also clear
            // that step. Otherwise a wide vehicle can release the pair and immediately veto the
            // same step forever. Reserve only the refused segment, never the entire stopped route.
            if (pair_blocker_[at] == pushed.object)
                lanes.push_back({{bodies_[at].position, body_proposed_[at]}, a.add(pushed.radius, bodies_[at].radius)});
        }
        const auto eighth = Fixed::scale / 8;
        Vec2 normal{};
        if (other.moving) {
            const auto wanted = leg_heading(a, other);
            const auto heading = math::sin_cos_turn(wanted);
            normal = {a.sub(zero, heading.sine), heading.cosine};
            const auto side = a.dot(direction, normal);
            query.facing = Fixed::from_raw(wanted.raw() + (side > zero ? eighth : -eighth));
            query.sweep = Fixed::from_raw(eighth);
            query.outside_radius = Fixed::from_ratio(33, 100).value(); // WLPA-57
        } else {
            const auto own = math::sin_cos_turn(pushed.facing);
            const bool lighter = pushed.group >= units::LandCollisionGroup::vehicle && pushed.group < other.group;
            const auto away = math::atan2_turn(direction.y, direction.x);
            query.facing = lighter && a.add(a.mul(direction.x, own.cosine), a.mul(direction.y, own.sine)) > zero
                ? pushed.facing : away ? away.value() : pushed.facing;
            const bool infantry = pushed.group == units::LandCollisionGroup::infantry;
            query.sweep = Fixed::from_raw(infantry ? 4 * eighth : 3 * eighth);
            query.outside_radius = infantry ? one : Fixed::from_raw(3 * Fixed::scale / 4); // WLPA-57
        }
        if (!a.valid) { c.search = LandContactSearch::no_route; return false; }
        const PushFilter filter(*this, pushed, other, room, lanes, grid, query, normal);
        query.filter = &filter;
        auto placement = land_find_open_position(grid, query);
        // The pair sweep can leave only a narrow exit between overlapping hard bodies. A half
        // turn sampled from just one peer can miss it entirely. Try the shared outward direction
        // under the same terrain, lane and swept clearance tests before giving up.
        if (placement.status == LandPlacementStatus::none && !other.moving && !pushed.single && soft_group(pushed.group)) {
            Vec2 outward{};
            unsigned overlaps = 0;
            for (const auto& peer : bodies_) {
                if (&peer == &pushed || peer.moving || peer.radius <= zero || passes_through(pushed, peer)
                    || (straggler_repulsion_ && !peer.pad && soft_group(peer.group))) continue;
                const auto offset = a.sub(pushed.position, peer.position);
                const auto gap = a.length(offset);
                if (gap <= zero || gap >= a.add(pushed.radius, peer.radius)) continue;
                outward = a.add(outward, a.mul(offset, a.div(one, gap)));
                ++overlaps;
            }
            if (a.valid && overlaps > 1 && outward != Vec2{}) {
                if (const auto heading = math::atan2_turn(outward.y, outward.x)) {
                    query.facing = heading.value();
                    query.sweep = zero;
                    query.outside_radius = zero;
                    placement = land_find_open_position(grid, query);
                }
            }
        }
        if (!a.valid || placement.status == LandPlacementStatus::none) {
            c.search = LandContactSearch::no_route; return false;
        }
        // As in the path-around: a lock that refuses the install is known before the search is charged (B2).
        for (const auto index : squad_members_[pushed.squad])
            if (state_.members[index].collision_lock != 0 && state_.members[index].collision_lock != other.object) {
                c.search = LandContactSearch::install_rejected; return false;
            }
        // WLPA-57: the body's own clear place resolves a walker's push without a route. Two idle bodies retry instead
        // (#6115). An off-angle sample can be closer than half a unit and still needs a route.
        if (placement.position == pushed.position) {
            c.search_succeeded = other.moving;
            c.search = LandContactSearch::no_route; return false;
        }
        LandPathRequest request;
        request.entity = pushed.object; request.mask = query.mask; request.radius = query.footprint;
        request.occupation_width = terrain_width(pushed);
        request.start = pushed.position; request.end = placement.position;
        const auto nodes = static_cast<std::uint64_t>(grid.cells().size());
        const auto unspent = std::numeric_limits<std::uint64_t>::max() - state_.contact_complexity;
        state_.contact_complexity += std::min(nodes, unspent);
        c.charged_nodes += std::min(nodes, std::numeric_limits<std::uint64_t>::max() - c.charged_nodes);
        if (!contact_arena_) contact_arena_ = std::make_unique<LandPathArena>();
        if (!other.moving && other.container && !other.pad && !pushed.single && !other.single
            && soft_group(pushed.group) && soft_group(other.group)
            && squad_members_[pushed.squad].size() > 1 && squad_members_[other.squad].size() > 1)
            filter.separate_before_turn(placement.position, settings.stopped_overlap);
        LandPath route;
        if (const auto via = filter.corner) {
            const auto length = a.add(a.length(a.sub(*via, request.start)), a.length(a.sub(request.end, *via)));
            if (!a.valid) { c.search = LandContactSearch::no_route; return false; }
            route = {LandPathStatus::found, {request.start, *via, request.end}, length};
        } else route = LandPathService::plan(grid, *contact_arena_, request);
        if (route.status != LandPathStatus::found || route.nodes.size() <= 1
            || !admissible_route(route, request.radius, request.mask, request.occupation_width)) { c.search = LandContactSearch::no_route; return false; }
        // WLPA-96: a faster follower may close up to the rear of a straight escape. At a
        // corner into a pocket, however, the next leg can turn back towards it. Leave room
        // for that turn instead of vetoing both actors at the corner until the route expires.
        if (other.moving && other.maximum_speed > pushed.maximum_speed) {
            for (std::size_t node = 2; node < route.nodes.size(); ++node) {
                const auto leg = a.sub(route.nodes[node], route.nodes[node - 1]);
                if (a.dot(direction, leg) > zero) continue;
                c.first_stopped = c.first == other.object;
                c.second_stopped = c.second == other.object;
                break;
            }
        }
        if (!a.valid) { c.search = LandContactSearch::no_route; return false; }
        c.search_succeeded = true; c.search = LandContactSearch::found; c.route_actor = pushed.object;
        squad.temporary_path = std::move(route); squad.temporary_next = 1;
        squad.temporary_first = c.first; squad.temporary_second = c.second;
        // The pushed container is idle: its base order is complete, so only the temporary route is walked.
        squad.next_node = squad.path.nodes.size();
        squad.order = LandMoveOrder::recovering;
        squad.following_start = std::min(squad.following_start, state_.tick);
        for (const auto index : squad_members_[pushed.squad]) state_.members[index].collision_lock = other.object;
        c.search = LandContactSearch::installed; c.installed = true; c.retry_remaining = land_contact_retry_visits;
        return true;
    };

    // LC-110/111: send idle infantry clear of the crusher's present leg. The result is the row's state: `fleeing` with a run
    // installed; `initial` for a body that needs no run or cannot start one now, which the next service looks at again, since
    // the crusher may turn onto a leg that does threaten it; `no_action` when there was no place to run to.
    struct FleeFilter final : LandPlacementFilter {
        const LandMovement& movement;
        const Body& prey; const Body& crusher;
        Fixed room;
        FleeFilter(const LandMovement& all, const Body& runs, const Body& from, Fixed padded)
            : movement(all), prey(runs), crusher(from), room(padded) {}
        [[nodiscard]] bool rejects(Vec2 at) const override {
            for (const auto& other : movement.bodies_) {
                if (&other == &prey || &other == &crusher || other.moving || other.squad == prey.squad || movement.airborne(other)) continue;
                Arithmetic a;
                if (a.length(a.sub(at, other.position)) < a.add(other.radius, room) || !a.valid) return true;
            }
            return false;
        }
    };
    const auto flee = [&](LandContact& c, const Body& prey, const Body& crusher) {
        auto& squad = state_.squads[prey.squad];
        c.search_succeeded = false; c.installed = false; c.route = LandContactRoute::ordinary;
        c.search = LandContactSearch::no_route;
        const bool standing = squad.order != LandMoveOrder::yielded && !builder_locked(prey.squad) && prey.maximum_speed > zero
            && std::none_of(squad_members_[prey.squad].begin(), squad_members_[prey.squad].end(),
                [&](std::size_t index) { return deploying_state(state_.members[index].state); });
        const auto lane = crusher_lane(prey, crusher);
        if (!standing || !lane) return LandContactState::initial;
        Arithmetic a;
        auto query = *lane;
        // The crusher is past it already.
        if (a.dot(a.sub(query.from, query.leg_start), a.sub(query.leg_end, query.leg_start)) <= zero || !a.valid) return LandContactState::initial;
        // WLPA-24: the padding against other bodies; the saved gap is the authored spacing times 20.
        const auto spacing = Fixed::from_raw(state_.members[prey.holder].gap.raw() / land_formation_spacing_scale);
        const FleeFilter filter(*this, prey, crusher, a.add(query.radius, land_placement_padding(query.radius, spacing)));
        query.filter = &filter;
        if (!a.valid) return LandContactState::no_action;
        for (const auto index : squad_members_[prey.squad])
            if (state_.members[index].collision_lock != 0 && state_.members[index].collision_lock != crusher.object) {
                c.search = LandContactSearch::install_rejected; return LandContactState::initial;
            }
        const auto place = land_find_flee_position(grid, query);
        if (place.status == LandPlacementStatus::exact) return LandContactState::initial; // clear of this leg
        if (place.status != LandPlacementStatus::adjusted) return LandContactState::no_action;
        LandPathRequest request;
        request.entity = prey.object; request.mask = query.mask; request.radius = query.footprint;
        request.occupation_width = terrain_width(prey);
        request.start = prey.position; request.end = place.position;
        const auto nodes = static_cast<std::uint64_t>(grid.cells().size());
        state_.contact_complexity += std::min(nodes, std::numeric_limits<std::uint64_t>::max() - state_.contact_complexity);
        c.charged_nodes += std::min(nodes, std::numeric_limits<std::uint64_t>::max() - c.charged_nodes);
        if (!contact_arena_) contact_arena_ = std::make_unique<LandPathArena>();
        auto route = LandPathService::plan(grid, *contact_arena_, request);
        if (route.status != LandPathStatus::found || route.nodes.size() <= 1
            || !admissible_route(route, request.radius, request.mask, request.occupation_width)) return LandContactState::no_action;
        c.search_succeeded = true; c.route_actor = prey.object;
        squad.temporary_path = std::move(route); squad.temporary_next = 1;
        squad.temporary_first = c.first; squad.temporary_second = c.second;
        squad.next_node = squad.path.nodes.size(); // an idle body has no order left to return to
        squad.order = LandMoveOrder::recovering;
        squad.following_start = std::min(squad.following_start, state_.tick);
        for (const auto index : squad_members_[prey.squad]) state_.members[index].collision_lock = crusher.object;
        c.search = LandContactSearch::installed; c.installed = true; c.retry_remaining = land_contact_retry_visits;
        return LandContactState::fleeing;
    };

    // WLPA-97: a squad whose contact has no way out ends its move where it stands, as an arrival would: a container's path is
    // complete (its soldiers finish passive slot recovery), a generic team releases its path. A temporary route the squad
    // walks is released with the row that owns it.
    const auto end_order = [&](std::size_t squad_index) {
        auto& s = state_.squads[squad_index];
        if (!order_active(s.order) && s.order != LandMoveOrder::yielded) return;
        if (s.temporary_first) for (auto& owner : state_.contacts)
            if (owner.first == s.temporary_first && owner.second == s.temporary_second && owner.state != LandContactState::resolved) {
                owner.state = LandContactState::resolved; release(owner);
            }
        s.order = LandMoveOrder::reached; s.yielding_to = 0;
        s.next_node = s.path.nodes.size();
        if (s.generic_team) {
            s.path = {}; s.next_node = 0;
            for (const auto member : squad_members_[squad_index]) {
                state_.members[member].next_node = 0; state_.members[member].temporary_next = 0;
            }
        }
    };
    // WLPA-97: the second failed resolution attempt without pair progress takes the terminal rung, which ends every hold of
    // the row: a terrain row, or a mover against an idle body it cannot path round or push, ends that move where it stands
    // (an idle body is never walked through); every other pair takes no_action (no maneuver, no veto between the two, the
    // soldiers steer).
    // WLPA-97 real progress: a body's straight-line distance to the end of its order (land_contact_no_gap without a moving
    // order: no baseline, not a zero distance). A pair row keeps, in its terrain_target (a terrain field no pair row uses),
    // each body's lowest distance at a failed attempt or at the progress that cleared one: x for the first body, y for the
    // second.
    const auto body_gap = [this](Arithmetic& arithmetic, const Body& body) {
        if (!body.moving || body.pad) return land_contact_no_gap; // LE-OCCUPY: a pad has no squad and no order
        const auto& path = state_.squads[body.squad].path;
        if (path.nodes.empty()) return land_contact_no_gap;
        return arithmetic.length(arithmetic.sub(path.nodes.back(), body.position));
    };
    const auto goal_gap = [&](Arithmetic& arithmetic, std::size_t index) {
        return index < body_count ? body_gap(arithmetic, bodies_[index]) : land_contact_no_gap;
    };
    const auto failed = [&](LandContact& c) {
        if (c.retry_failed) return true;
        c.retry_failed = true;
        if (c.second) {
            Arithmetic arithmetic;
            const auto first = goal_gap(arithmetic, body_index(c.first)), second = goal_gap(arithmetic, body_index(c.second));
            if (arithmetic.valid)
                c.terrain_target = {std::min(c.terrain_target.x, first), std::min(c.terrain_target.y, second)};
        }
        return false;
    };
    const auto exhaust = [&](LandContact& c, std::size_t x, std::size_t y) {
        c.first_stopped = false; c.second_stopped = false;
        c.first_speed_limit.reset(); c.second_speed_limit.reset();
        if (c.kind == LandContactKind::terrain) {
            end_order(bodies_[x].squad);
            c.state = LandContactState::resolved;
            return;
        }
        if (c.kind == LandContactKind::moving_stopped) {
            end_order(bodies_[bodies_[x].moving ? x : y].squad);
            c.state = LandContactState::resolved; release(c);
            return;
        }
        c.state = LandContactState::no_action;
    };
    // WLPA-97: the pair has spent its search budget. The charge is the row's own saved account (LR3-02/03).
    const auto spent = [&](const LandContact& c) {
        return c.charged_nodes / land_contact_search_budget >= grid.cells().size();
    };
    // WLPA-97: another body held the squad in the latest step (any body of a generic team).
    const auto held_by_body = [&](const Body& body) {
        const auto held = [&](std::size_t index) { return index < body_count && pair_blocker_[index] != 0; };
        if (!state_.squads[body.squad].generic_team) return held(body_index(body.object));
        for (const auto member : squad_members_[body.squad]) if (held(body_index(state_.members[member].object))) return true;
        return false;
    };
    // A squad on a push route has no order of its own: it was idle and is idle again once the route is released.
    const auto own_order = [&](const Body& body) {
        if (body.pad || !body.moving) return false;
        const auto& s = state_.squads[body.squad];
        return s.generic_team || s.next_node < s.path.nodes.size();
    };
    // WLPA-97: a pair with a spent budget whose push failed again. The pusher's move ends in front of the idle body it could
    // not clear: the pushed body walks its route, so the pair looks like two moving bodies and no_action would only last until
    // it stops. Two idle bodies stay where they stand: the row remains, or the overlap would start the same push again for
    // ever. Before the budget is spent two idle bodies try again on the same row, so that their searches add up.
    const auto exhaust_push = [&](LandContact& c, std::size_t pushed, std::size_t pusher) {
        c.first_stopped = false; c.second_stopped = false;
        c.first_speed_limit.reset(); c.second_speed_limit.reset();
        auto& idle = state_.squads[bodies_[pushed].squad];
        if (order_active(idle.order) && idle.next_node == idle.path.nodes.size()) idle.order = LandMoveOrder::reached;
        if (own_order(bodies_[pusher])) {
            if (!spent(c)) { exhaust(c, body_index(c.first), body_index(c.second)); return; }
            end_order(bodies_[pusher].squad);
            c.state = LandContactState::resolved; release(c);
            return;
        }
        c.kind = LandContactKind::stopped_stopped;
        c.state = spent(c) ? LandContactState::no_action : LandContactState::initial;
        if (!spent(c)) c.retry_failed = false;
    };

    bool service_valid = true;
    const auto service = [&](LandContact& c, bool pathfinding) {
        // A row that another row's terminal rung resolved earlier in this pass keeps that outcome.
        if (c.state == LandContactState::resolved) return;
        const auto x = body_index(c.first), y = c.second ? body_index(c.second) : body_count;
        if (x == body_count || (c.second && y == body_count)) {
            c.state = LandContactState::resolved; release(c); return;
        }
        const auto& a = bodies_[x];
        const bool first_progressed = a.progress > c.first_progress;
        const bool second_progressed = y < body_count && bodies_[y].progress > c.second_progress;
        c.first_progress = a.progress;
        if (y < body_count) c.second_progress = bodies_[y].progress;
        if (c.installed) {
            const auto actor = body_index(c.route_actor);
            if (actor == body_count) { c.state = LandContactState::resolved; release(c); return; }
            const auto route_index = bodies_[actor].squad;
            const auto& route_squad = state_.squads[route_index];
            bool actor_progressed = c.route_actor == c.first ? first_progressed : second_progressed;
            // A recovery can run all the way to the actor's destination. The
            // peer waits only until the actor has completed the first leg and
            // stands clear: stock squads were held for up to 40 seconds by
            // vehicles more than 400 away. A first leg can be the whole way, so an
            // actor that has walked the clear distance and stands at twice that distance
            // is enough too. A faster vehicle waiting behind the actor can resume as
            // soon as it moves clear, even on a long first leg.
            // Keep the actor's tracker and lock. The sweep still guards both.
            if (c.state == LandContactState::recovery && y < body_count && (c.first_stopped || c.second_stopped)
                && !soft_group(bodies_[actor].group)) {
                const auto& peer = bodies_[c.first_stopped ? x : y];
                if (!state_.squads[peer.squad].temporary_first) {
                    const auto& pair = contact_observations_[static_cast<std::size_t>(&c - state_.contacts.data())];
                    Arithmetic geo;
                    const auto reach = geo.add(grid.terrain().spacing(), geo.add(a.radius, bodies_[y].radius));
                    if (!geo.valid) { service_valid = false; return; }
                    const auto& leg = route_squad.temporary_path.nodes;
                    const bool walked_away = !leg.empty() && pair.score >= geo.add(reach, reach)
                        && geo.length(geo.sub(bodies_[actor].position, leg.front())) >= reach;
                    const bool resume = route_squad.temporary_next > 1 || walked_away
                        || (!soft_group(peer.group) && actor_progressed
                        && peer.maximum_speed > bodies_[actor].maximum_speed);
                    if (!geo.valid) { service_valid = false; return; }
                    if (resume && !pair.predicts && pair.score >= reach) {
                        c.first_stopped = false;
                        c.second_stopped = false;
                    }
                }
            }
            // A generic team's route lasts until its last member's tracker ends, so the whole team is watched: any member
            // that committed a moving speed or is turning in place is progress (#5996, B4). This reads committed state only.
            if (route_squad.generic_team) for (const auto member : squad_members_[route_index]) {
                const auto& m = state_.members[member];
                actor_progressed |= m.collision_speed > zero || m.state == LandWalkState::turning;
            }
            // A lone body's container walks ahead of its turn in place until the lag holds it (WLPA-30). The rest of the turn is
            // progress too, so the route is not released before the body has turned towards it (#12893).
            else if (!route_squad.has_formation && squad_members_[route_index].size() == 1)
                actor_progressed |= state_.members[squad_members_[route_index].front()].state == LandWalkState::turning;
            c.motion_observed |= actor_progressed;
            const bool owned = route_squad.temporary_first == c.first && route_squad.temporary_second == c.second;
            // The overlap threshold admits an idle push. It cannot finish one: a
            // turn alone can shrink the projected box before the actor is clear.
            if (!owned || route_squad.temporary_next == route_squad.temporary_path.nodes.size()) {
                c.state = LandContactState::resolved; release(c);
            } else if (!actor_progressed && (c.kind == LandContactKind::moving_moving
                || (c.kind == LandContactKind::moving_stopped && c.state == LandContactState::path_around
                    && c.retry_failed && c.terrain_target.x != land_contact_no_gap && c.terrain_target.y != land_contact_no_gap))
                && (c.state == LandContactState::path_around || (c.state == LandContactState::recovery
                    && soft_group(bodies_[actor == x ? y : x].group))) && pair_blocker_[actor]
                && pair_blocker_[actor] != c.first && pair_blocker_[actor] != c.second
                && (c.retry_failed || route_squad.temporary_next > 1)
                && c.retry_remaining <= land_contact_retry_visits / 2) {
                // Yield the tracker to the actual sweep blocker. A stalled
                // detour against a different body cannot finish this order.
                // Two recorded goal distances mean both bodies had orders.
                // If one has since stopped, give the new idle obstacle its
                // own attempt. A fresh idle row has only one goal distance,
                // so alternating sweep blockers cannot renew this allowance.
                const bool exhausted = c.retry_failed && c.kind == LandContactKind::moving_moving;
                release(c);
                c.installed = false;
                if (exhausted) exhaust(c, x, y);
                else c.state = LandContactState::resolved;
            } else if (actor_progressed) {
                // WLPA-97: walking a contact route keeps a failed attempt. A route that creeps and stalls, chosen again
                // after a failure, takes the terminal rung when it is released (the partner it holds used to wait for ever
                // while each new route cleared the failure with its first step).
                c.retry_remaining = land_contact_retry_visits;
            } else if (c.retry_remaining > 0 && --c.retry_remaining == 0) {
                // WLPA-96: an installed route whose team makes no progress for the retry count is released. WLPA-97: the row
                // is kept and the release is a failed attempt, so the same route chosen again and failing again ends the row
                // instead of starting over with no history (C5).
                // A terrain route its actor could not walk because another contact row held the actor (stopped, or capped to
                // zero speed by a pair it yields to, or stopped by the pair sweep) stalled on the crowd, not on the ground: it
                // is released and searched again after the retry count but is no failed attempt, so the terminal rung (our
                // liveness guard, WLPA-97) does not end the move where the crowd held it. Stock Naboo mixed order: a squad
                // yielding to a walker ended its move 500 short.
                // A detour that passed waypoints before a different body stopped it
                // has escaped the original pair. Release its lock so the new blocker
                // can be serviced instead of ending the order on the old pair's retry.
                if ((c.state == LandContactState::path_around || (c.state == LandContactState::recovery
                        && !c.first_stopped && !c.second_stopped))
                    && c.kind == LandContactKind::moving_stopped && route_squad.temporary_next > 1 && y < body_count) {
                    const auto& pair = contact_observations_[static_cast<std::size_t>(&c - state_.contacts.data())];
                    Arithmetic geo;
                    // A soft mover can also be held by steering without a
                    // sweep blocker. Once clear, retry against the current
                    // crowd instead of exhausting the departed obstacle.
                    const bool recheck = c.state == LandContactState::recovery
                        || (!c.retry_failed && soft_group(bodies_[actor].group));
                    const bool clear = recheck && !pair.predicts && repulsion_done(geo, a, bodies_[y], pair.predicts);
                    if (!geo.valid) { service_valid = false; return; }
                    // A third body can veto even the first detour. Holding both
                    // partners to retry the old pair hides the new blocker from
                    // the sweep. Hand it the route now, keeping the old search
                    // charge so alternating blockers cannot renew the budget.
                    const auto blocker = pair_blocker_[actor];
                    const bool third_body = blocker && blocker != c.first && blocker != c.second;
                    if (!spent(c) && (clear || (third_body && (c.retry_failed || c.state == LandContactState::path_around)))) {
                        release(c);
                        c.installed = false; c.retry_failed = false;
                        c.first_stopped = false; c.second_stopped = false;
                        c.first_speed_limit.reset(); c.second_speed_limit.reset();
                        c.state = LandContactState::initial; c.search = LandContactSearch::none;
                        c.deadlock_remaining = 30; c.recorded_member = 0;
                        c.retry_remaining = land_contact_retry_visits;
                        return;
                    }
                }
                bool crowd_held = false;
                if (c.kind == LandContactKind::terrain) {
                    const auto id = bodies_[actor].object;
                    crowd_held = pair_blocker_[actor] != 0;
                    for (const auto& other : state_.contacts) {
                        if (&other == &c || other.state == LandContactState::resolved || other.kind == LandContactKind::terrain) continue;
                        if (other.state == LandContactState::follower_speed || other.state == LandContactState::offset_exchange) continue;
                        if (id == other.first && (other.first_stopped || (other.first_speed_limit && *other.first_speed_limit <= zero)))
                            crowd_held = true;
                        if (id == other.second && (other.second_stopped || (other.second_speed_limit && *other.second_speed_limit <= zero)))
                            crowd_held = true;
                    }
                }
                const bool push_route = c.state == LandContactState::infantry_push;
                release(c);
                c.installed = false; c.retry_remaining = land_contact_retry_visits;
                // LC-110: a stuck runner gives up; the crusher's order is no concern of this row.
                if (y < body_count && runner(a, bodies_[y])) { c.state = LandContactState::no_action; return; }
                if (c.state == LandContactState::infantry_push) {
                    // The pushed container was idle. Its temporary recovery made it look like a mover in this visit's
                    // snapshot. Restore the original roles before retrying: otherwise the next subtype change clears
                    // both holds, the prediction misses and a new row starts without the failure (Naboo mixed detour).
                    const auto pusher = actor == x ? y : x;
                    c.kind = bodies_[pusher].moving ? LandContactKind::moving_stopped : LandContactKind::stopped_stopped;
                    if (c.kind == LandContactKind::moving_stopped) {
                        // Only the pushed body's detour stalled. A mover that walked clear
                        // during that detour must keep its base route. A held pair can
                        // also predict no collision, so require actual mover progress.
                        const auto& pair = contact_observations_[static_cast<std::size_t>(&c - state_.contacts.data())];
                        if (bodies_[pusher].collision_speed > zero && (pusher == x ? first_progressed : second_progressed)
                            && !pair.predicts) {
                            c.state = LandContactState::resolved;
                            return;
                        }
                        if (failed(c)) {
                            auto& idle = state_.squads[route_index]; // released above: idle again
                            if (order_active(idle.order) && idle.next_node == idle.path.nodes.size()) idle.order = LandMoveOrder::reached;
                            end_order(bodies_[pusher].squad);
                            c.state = LandContactState::resolved;
                        } else {
                            c.state = LandContactState::unresolvable;
                            c.first_stopped = true; c.second_stopped = true;
                        }
                        return;
                    }
                }
                if (c.kind == LandContactKind::terrain) c.state = LandContactState::unresolvable;
                else if (c.kind == LandContactKind::stopped_stopped) c.state = LandContactState::retry_later;
                else if (c.state == LandContactState::recovery) {
                    c.state = LandContactState::deadlocked; // a failed escape: the deadlock is not entered afresh
                } else {
                    c.state = LandContactState::unresolvable; c.first_stopped = true; c.second_stopped = true;
                }
                // WLPA-97: a body stood on the detour round closed ground. That says nothing about the ground, and the pair has
                // its own row for it, which could only watch while this route was installed. The mover tries again as long as
                // the budget lasts.
                if (c.kind == LandContactKind::terrain && !spent(c) && (crowd_held || held_by_body(bodies_[actor]))) return;
                if (failed(c)) {
                    if (push_route) exhaust_push(c, actor, actor == x ? y : x);
                    else exhaust(c, x, y);
                }
            }
            return;
        }
        // WLPA-97: only real progress clears a failed attempt: a body at least one cell pitch closer to the end of its order
        // than its lowest distance at the last failed attempt (or the last clear). A nudge or a turn in place is not enough
        // (a released route used to turn into a speed row, count a nudge as progress and be chosen again for ever). Each
        // clear lowers the baseline by a pitch, so a pair clears a bounded number of times. A deadlocked row keeps it
        // (LR3-07 escape admission); a terrain row ends when its step is admitted.
        bool cleared = false;
        if (c.retry_failed && c.second && c.state != LandContactState::deadlocked) {
            Arithmetic arithmetic;
            const auto pitch = grid.terrain().spacing();
            const auto first = goal_gap(arithmetic, x), second = goal_gap(arithmetic, y);
            // A body idle at the failure has no baseline: the first visit it moves sets one and clears nothing (review R1).
            const auto progressed = [&](Fixed now, Fixed& baseline) {
                if (now == land_contact_no_gap) return false;
                if (baseline == land_contact_no_gap) { baseline = now; return false; }
                return arithmetic.add(now, pitch) <= baseline;
            };
            const bool first_real = progressed(first, c.terrain_target.x);
            const bool second_real = progressed(second, c.terrain_target.y);
            if (arithmetic.valid && (first_real || second_real)) {
                c.retry_failed = false; cleared = true;
                c.terrain_target = {std::min(c.terrain_target.x, first), std::min(c.terrain_target.y, second)};
            }
        }
        if (c.kind == LandContactKind::terrain) {
            // A body without a moving order takes no step, so it has no refused step to resolve.
            if (!a.moving) { c.state = LandContactState::resolved; return; }
            // Keep denied terrain requests even when their zero speed prevents a fresh physical
            // collision. Recheck the retained blocked segment against the current committed grid with the movement's own
            // segment test, so the row is cleared only when the next step is admitted (C4).
            const auto* held = held_object(a, c);
            const auto from = held ? held->position : a.position;
            {
                // An endpoint outside the fixed-point range is a diagnostic, not a route outcome.
                Arithmetic range;
                static_cast<void>(range.length(range.sub(c.terrain_target, from)));
                if (!range.valid) { service_valid = false; return; }
            }
            if (land_segment_admitted(grid, from, c.terrain_target, terrain_radius(a), terrain_mask(a), terrain_width(a))) {
                c.state = LandContactState::resolved; return;
            }
            if (c.state == LandContactState::unresolvable) {
                // A container that creeps ahead of its held object makes no progress for it.
                if (first_progressed && !held) c.retry_remaining = land_contact_retry_visits;
                else if (c.retry_remaining > 0) --c.retry_remaining;
                if (c.retry_remaining > 0) return;
            }
            if (!pathfinding) { c.search = LandContactSearch::quota_denied; return; }
            c.retry_remaining = land_contact_retry_visits;
            // A held object cannot walk the route another row gave its container, and that route refuses this row's search.
            // From the second attempt on, end that route as the terminal rung does. The first attempt leaves a brief
            // refusal, which the object turns out of, to the route it already has.
            if (const auto& walker = state_.squads[a.squad]; held && c.retry_failed && walker.temporary_first
                && !walker.path.nodes.empty() && (walker.temporary_first != c.first || walker.temporary_second != c.second)) {
                const auto first = walker.temporary_first, second = walker.temporary_second;
                for (auto& owner : state_.contacts)
                    if (owner.first == first && owner.second == second && owner.state != LandContactState::resolved) {
                        owner.state = LandContactState::resolved; release(owner);
                    }
            }
            // WLPA-36: the terrain record acts on the colliding body (a container or a generic member). A failed search is
            // unresolvable and searches again after the WLPA-92 retry count (quota still applies).
            if (path_around(c, x, body_count)) { c.state = LandContactState::resolving; return; }
            c.state = LandContactState::unresolvable;
            // WLPA-97: refused because the squad walks the route of another contact. Nothing was searched, and that route ends by
            // itself (WLPA-96), so this is no failed attempt. A held object cannot walk that route: its refusal counts, and the
            // second attempt ends the route (above).
            if (!held && c.search == LandContactSearch::install_rejected && state_.squads[a.squad].temporary_first) return;
            if (failed(c)) exhaust(c, x, body_count);
            return;
        }
        const auto& b = bodies_[y];
        Arithmetic arithmetic;
        const auto& observation = contact_observations_[static_cast<std::size_t>(&c - state_.contacts.data())];
        if (a.pad || b.pad) {
            // LE-OCCUPY (WLPA-66, FD-82): a pad is the stopped counterpart of a body that can never move, yield or be pushed.
            const auto mover = a.pad ? y : x, pad = a.pad ? x : y;
            const auto& walker = bodies_[mover];
            if (!observation.predicts) { c.state = LandContactState::resolved; release(c); return; }
            c.score = observation.score;
            const auto& walker_squad = state_.squads[walker.squad];
            c.primary = bodies_[pad].object;
            if (walker_squad.temporary_first) {
                // Another contact already owns this squad's temporary tracker: observe it (as for any pair).
                c.state = LandContactState::existing_path;
                c.first_stopped = false; c.second_stopped = false;
                c.first_speed_limit.reset(); c.second_speed_limit.reset();
                return;
            }
            if (c.state == LandContactState::existing_path) { c.state = LandContactState::initial; return; }
            if (c.kind == LandContactKind::stopped_stopped) {
                // The mover stopped: an idle body beside a pad has nothing to resolve (see discovery).
                c.state = LandContactState::resolved; release(c);
                return;
            }
            const bool progressed = first_progressed || second_progressed;
            const bool searched_before = c.state == LandContactState::unresolvable;
            if (searched_before) {
                if (progressed) c.retry_remaining = land_contact_retry_visits;
                else if (c.retry_remaining > 0) --c.retry_remaining;
                if (c.retry_remaining > 0) return;
            }
            if (!pathfinding) { c.search = LandContactSearch::quota_denied; return; }
            c.retry_remaining = land_contact_retry_visits;
            c.first_speed_limit.reset(); c.second_speed_limit.reset();
            c.route = LandContactRoute::ordinary;
            c.first_stopped = false; c.second_stopped = false;
            // WLPA-57 as for any stopped body: a move that ends on the pad is cut short before it touches it.
            if (ends_on(walker, bodies_[pad]) && truncate(mover, pad, c)) { c.state = LandContactState::resolved; release(c); return; }
            if (path_around(c, mover, pad)) { c.state = LandContactState::path_around; return; }
            // WLPA-97 (#4840): a mover against an idle body it cannot path round ends that move where it stands (an idle body
            // is never walked through, and a pad has no push to fall back on). The first failed attempt retries after the retry
            // count; the second one without real progress takes the terminal rung, which ends the mover's order.
            c.state = LandContactState::unresolvable;
            c.first_stopped = true; c.second_stopped = true;
            if (failed(c)) exhaust(c, x, y);
            return;
        }
        const auto& as = state_.squads[a.squad];
        const auto& bs = state_.squads[b.squad];
        if (const auto* prey = runner(a, b)) {
            // LC-110: only the infantry acts. The row never carries a stop, a speed limit or a failure that ends an order.
            c.first_stopped = false; c.second_stopped = false;
            c.first_speed_limit.reset(); c.second_speed_limit.reset();
            if (!observation.predicts) { c.state = LandContactState::resolved; release(c); return; }
            c.score = observation.score;
            const auto& crusher = prey == &a ? b : a;
            c.primary = crusher.object;
            if (c.state == LandContactState::no_action) return;
            if (state_.squads[prey->squad].temporary_first) { c.state = LandContactState::existing_path; return; }
            if (c.state == LandContactState::existing_path) { c.state = LandContactState::initial; return; }
            if (!pathfinding) { c.search = LandContactSearch::quota_denied; return; }
            if (prey->moving) {
                // A walking squad goes round the crusher at its ordinary speed and returns to its order.
                c.route = LandContactRoute::ordinary;
                const auto actor = prey == &a ? x : y;
                c.state = path_around(c, actor, actor == x ? y : x) ? LandContactState::path_around : LandContactState::no_action;
                return;
            }
            c.state = flee(c, *prey, crusher);
            return;
        }
        // LR3-09 prediction recheck precedes all role or maneuver selection. A retained repulsion row is the steering
        // gate (WLPA-59): it lives until the pair is past each other or out of reach, not only while a hit is predicted.
        if (c.state == LandContactState::repulsion && straggler_repulsion_) {
            if (repulsion_done(arithmetic, a, b, observation.predicts)) { c.state = LandContactState::resolved; release(c); return; }
        } else if (!observation.predicts && c.state == LandContactState::no_action
            && observation.score <= arithmetic.add(grid.terrain().spacing(), arithmetic.add(a.radius, b.radius))) {
            // The sweep records only its first blocker. Keep the release
            // while a second contact still holds the pair together.
            return;
        } else if (!observation.predicts && !(c.state == LandContactState::unresolvable && c.retry_failed
                       && c.first_stopped && c.second_stopped)) {
            // WLPA-97 (our liveness guard): a failed pair that this row itself holds at zero speed predicts no hit only
            // because it holds them. Resolving it there dropped the failed attempt with the row, the pair met again the next
            // visit as a new row, and a stalled route was chosen for ever (stock Tatooine mixed choke: a squad wedged between
            // two idle walkers re-took the same 2-node route every 33 ticks, its tank waiting behind it for 5000 ticks). The
            // row waits its retry count and searches again; a second failure takes the terminal rung.
            //
            // WLPA-97: a body that turns in place takes no step, so for those ticks the sweep holds nothing and the prediction
            // follows a route that may lead away. A row that has searched therefore waits, without a hold, until a body is a
            // cell closer to its goal or both moves end; a new row would find the pair later with nothing spent, and the ladder
            // would start again for ever. It waits at any distance: a third body can hold the mover far from the one its route
            // went round. Its failed attempt is forgotten as long as the budget lasts (a crowd thins out, and a mover that
            // gives up early stands in the way of the rest); after that it counts, and the terminal rung lasts until the
            // bodies are a cell apart.
            const auto pitch = grid.terrain().spacing();
            const bool terminal = c.state == LandContactState::no_action && spent(c);
            const auto closer = [&](std::size_t body, Fixed baseline) {
                const auto gap = goal_gap(arithmetic, body);
                return gap != land_contact_no_gap && baseline != land_contact_no_gap && arithmetic.add(gap, pitch) <= baseline;
            };
            // The check above lowers the baseline when it clears a failed attempt, so its result counts too.
            const bool advanced = cleared || closer(x, c.terrain_target.x) || closer(y, c.terrain_target.y);
            const auto together = arithmetic.add(arithmetic.add(a.radius, b.radius), pitch);
            const bool kept = (a.moving || b.moving) && !passes_through(a, b) && arithmetic.valid
                && (terminal ? observation.score < together : c.charged_nodes > 0 && !advanced);
            if (!kept) { c.state = LandContactState::resolved; release(c); return; }
            c.score = observation.score;
            c.first_stopped = false; c.second_stopped = false;
            c.first_speed_limit.reset(); c.second_speed_limit.reset();
            if (!terminal) {
                if (!spent(c)) c.retry_failed = false;
                c.state = LandContactState::initial; c.search = LandContactSearch::none;
                c.deadlock_remaining = 30; c.recorded_member = 0;
                c.retry_remaining = land_contact_retry_visits;
            }
            return;
        }
        c.score = observation.score;
        if (c.state == LandContactState::no_action) {
            // WLPA-97 terminal rung: no maneuver and no hold until the pair no longer meets (the recheck above).
            c.first_stopped = false; c.second_stopped = false;
            c.first_speed_limit.reset(); c.second_speed_limit.reset();
            return;
        }
        const auto& holder_a = state_.members[a.holder]; const auto& holder_b = state_.members[b.holder];
        if (as.temporary_first || bs.temporary_first) {
            // Another contact already owns this squad's temporary tracker. Observe that
            // path rather than adding a second lock or stopping the admitted maneuver.
            c.state = LandContactState::existing_path;
            c.first_stopped = false; c.second_stopped = false;
            c.first_speed_limit.reset(); c.second_speed_limit.reset();
            return;
        }
        if (c.state == LandContactState::existing_path) { c.state = LandContactState::initial; return; }
        if (c.kind == LandContactKind::stopped_stopped) {
            // WLPA-57: two idle bodies overlapping by more than the coefficient: one is chosen (not deployed, then the
            // quicker escape) and its whole container walks to a nearby open spot. Attack state is not visible here.
            const auto deployed = [&](const Body& body) {
                if (!body.container) return deploying_state(state_.members[body.member].state);
                for (const auto index : squad_members_[body.squad]) if (deploying_state(state_.members[index].state)) return true;
                return false;
            };
            if (c.state == LandContactState::retry_later) {
                if (first_progressed || second_progressed) c.retry_remaining = land_contact_retry_visits;
                else if (c.retry_remaining > 0) --c.retry_remaining;
                if (c.retry_remaining > 0) return;
            }
            const bool a_free = a.container && !deployed(a), b_free = b.container && !deployed(b);
            if (!a_free && !b_free) {
                c.state = LandContactState::retry_later; c.retry_remaining = land_contact_retry_visits;
                if (failed(c)) exhaust(c, x, y);
                return;
            }
            if (!pathfinding) { c.search = LandContactSearch::quota_denied; return; }
            c.retry_remaining = land_contact_retry_visits;
            const bool move_a = a_free && (!b_free || a.maximum_speed >= b.maximum_speed);
            c.primary = move_a ? b.object : a.object;
            if (push(c, move_a ? x : y, move_a ? y : x)) { c.state = LandContactState::infantry_push; return; }
            c.state = LandContactState::retry_later;
            if (failed(c)) exhaust(c, x, y);
            return;
        }
        if (a.squad == b.squad) {
            if (holder_a.offset_compatible && holder_b.offset_compatible && holder_a.slot != holder_b.slot) {
                c.state = LandContactState::offset_exchange;
                c.first_stopped = false; c.second_stopped = false;
            } else {
                c.state = LandContactState::follower_speed;
                c.first_stopped = holder_a.slot.x < holder_b.slot.x || (holder_a.slot.x == holder_b.slot.x && a.object < b.object);
                c.second_stopped = !c.first_stopped;
            }
            return;
        }
        // WLPA-83: two moving soft bodies of different squads, opposed or crossing, both keep their speed and their
        // soldiers steer apart; the row is only the steering gate.
        if (c.kind == LandContactKind::moving_moving && soft_opposed(a, b, straggler_repulsion_)) {
            c.state = LandContactState::repulsion;
            c.first_speed_limit.reset(); c.second_speed_limit.reset();
            c.first_stopped = false; c.second_stopped = false;
            return;
        }
        // WLPA-97 liveness guard (a remake choice, not a retail rule): the debug build's same-direction pair is never held
        // hard, and nothing shows it running the LR3-11 deadlock check there. Our pair sweep can hold a same-direction pair
        // still, so such a pair (both speeds below their acceleration thresholds, no progress) reuses the LR3-11 count and
        // escape; before, two hard bodies holding each other in this role waited for ever (stock Naboo/Endor mixed group
        // orders froze M1s, AT-STs and squads at the start).
        const bool held_same_direction = c.kind == LandContactKind::moving_moving && observation.same_direction
            && (c.state == LandContactState::deadlocked || c.state == LandContactState::recovery
                || land_deadlock_visit(c, a.assigned_speed, b.assigned_speed, a.collision_speed, b.collision_speed,
                    a.acceleration, b.acceleration, true, first_progressed || second_progressed));
        if (c.kind == LandContactKind::moving_moving && observation.same_direction && !held_same_direction) {
            c.state = LandContactState::same_direction_speed;
            // WLPA-98: a generic member can have an individual bonus. Preserve the existing squad fallback otherwise.
            const auto leader_limit = [&](const Body& body, const LandMovingSquad& squad) {
                return body.generic ? state_.members[body.member].research_maximum.value_or(squad.maximum_speed)
                                    : squad.speed_limit();
            };
            c.first_speed_limit = observation.first_behind ? std::optional<Fixed>{leader_limit(b, bs)} : std::nullopt;
            c.second_speed_limit = observation.first_behind ? std::nullopt : std::optional<Fixed>{leader_limit(a, as)};
            c.first_stopped = false; c.second_stopped = false;
            return;
        }
        c.primary = observation.primary;
        const bool soft_pair = straggler_repulsion_ && soft_group(a.group) && soft_group(b.group);
        // LR3-17 / WLPA-57: soft bodies use local repulsion against a stopped soft body, unless the move would end on it.
        // WLPA-82: the authored class of the two bodies is the eligibility, not the object kind.
        if (soft_pair && c.kind == LandContactKind::moving_stopped
            && !ends_on(a.moving ? a : b, a.moving ? b : a)
            && (pathfinding || c.state == LandContactState::repulsion)) {
            c.state = LandContactState::repulsion;
            c.first_speed_limit.reset(); c.second_speed_limit.reset();
            c.first_stopped = false; c.second_stopped = false;
            return;
        }
        const auto primary = c.primary == c.first ? x : y;
        const bool progressed = first_progressed || second_progressed;
        bool entered = false;
        if (c.kind == LandContactKind::moving_moving
            && land_deadlock_visit(c, a.assigned_speed, b.assigned_speed, a.collision_speed,
                b.collision_speed, a.acceleration, b.acceleration, true, progressed)) {
            // WLPA-97 (#6845): entering the deadlock keeps a failed attempt of the same ladder (the path-around that stalled, the
            // search that failed), so the first escape that fails after it is the second failure and takes the terminal rung. The
            // entry visit itself escapes at once and is ordinary service (LR3-07 first escape, quota exempt): `entered` is local,
            // nothing is saved, and a restore always lands after it.
            entered = c.state != LandContactState::deadlocked;
            if (entered) c.retry_remaining = land_contact_retry_visits;
            c.state = LandContactState::deadlocked;
        }
        if (c.state == LandContactState::deadlocked) {
            c.first_speed_limit.reset(); c.second_speed_limit.reset();
            // LR3-12/13: only retained deadlocking moving-pair contacts count as blocking sources.
            std::size_t sources = 0;
            for (const auto& peer : state_.contacts)
                if (peer.kind == LandContactKind::moving_moving
                    && (peer.state == LandContactState::deadlocked || peer.state == LandContactState::recovery)
                    && (peer.first == c.primary || peer.second == c.primary)) ++sources;
            c.first_stopped = c.primary != c.first; c.second_stopped = c.primary != c.second;
            if (sources != 1) {
                // LR3-12/13 gives no escape to a primary with several deadlocked sources. WLPA-97: each retry count of visits
                // without pair progress is a failed attempt, and the second one takes the terminal rung (#5995, C1).
                if (progressed) c.retry_remaining = land_contact_retry_visits;
                else if (c.retry_remaining > 0) --c.retry_remaining;
                if (c.retry_remaining > 0) return;
                c.retry_remaining = land_contact_retry_visits;
                if (failed(c)) exhaust(c, x, y);
                return;
            }
            if (c.retry_failed && !entered) {
                // A failed escape waits like an unresolvable row (WLPA-92): it searches again only after the retry count of
                // visits without pair progress, and then through quota admission (#4840 liveness, B3: it used to search on
                // every admitted tick and could take the only admission of a large map for ever).
                // The count runs in ordinary service; the retry itself is queued (needs_path) once the count is spent.
                if (progressed) { c.retry_remaining = land_contact_retry_visits; return; }
                if (c.retry_remaining > 0) { --c.retry_remaining; return; }
                if (!pathfinding) { c.search = LandContactSearch::quota_denied; return; }
            }
            const auto actor = c.primary == c.first ? x : y;
            const auto aa = math::sin_cos_turn(a.facing), ba = math::sin_cos_turn(b.facing);
            const bool opposed = arithmetic.dot({aa.cosine, aa.sine}, {ba.cosine, ba.sine}) <= zero;
            c.route = opposed ? LandContactRoute::escape_opposed : LandContactRoute::escape_aligned;
            if (path_around(c, actor, actor == x ? y : x)) {
                c.state = LandContactState::recovery;
            } else {
                c.retry_remaining = land_contact_retry_visits;
                if (failed(c)) exhaust(c, x, y);
            }
            return;
        }
        if (c.state == LandContactState::unresolvable) {
            if (progressed) c.retry_remaining = land_contact_retry_visits;
            else if (c.retry_remaining > 0) --c.retry_remaining;
            if (c.retry_remaining > 0) return;
        }
        if (!pathfinding) {
            c.search = LandContactSearch::quota_denied;
            return;
        }
        c.retry_remaining = land_contact_retry_visits;
        c.first_speed_limit.reset(); c.second_speed_limit.reset();
        const bool pass = holder_a.pass_admitted && holder_b.pass_admitted;
        c.route = pass ? LandContactRoute::pass : LandContactRoute::ordinary;
        const auto actor = pass ? primary : primary == x ? y : x;
        const auto blocker = actor == x ? y : x;
        c.first_stopped = false; c.second_stopped = false;
        // WLPA-57: a moving body whose move ends on a stopped body first tries to cut the move short (the mover then
        // stops at once), then a path around it, then pushes the stopped container away, then retries at zero speed.
        if (c.kind == LandContactKind::moving_stopped && actor == (a.moving ? x : y)
            && ends_on(bodies_[actor], bodies_[blocker]) && truncate(actor, blocker, c)) {
            c.state = LandContactState::resolved; release(c);
            return;
        }
        if (path_around(c, actor, blocker)) {
            c.state = pass ? LandContactState::pass : LandContactState::path_around;
            return;
        }
        // LR3-10: opposing moving actors can swap roles without rechecking quota within setup.
        // A lock refusal is known before the search (B2) and says nothing about a route, so after any failed path-around the
        // role swap and the push run (review #4840 F1): as on main when no route existed; where main found a route and was
        // then refused by the lock it skipped them.
        if (c.kind == LandContactKind::moving_moving && path_around(c, blocker, actor)) {
            c.primary = bodies_[actor].object; c.state = LandContactState::path_around; return;
        }
        // WLPA-57: a moving body never pushes a hostile idle body aside (#6062); the pair goes on to retry and then the terminal rung.
        if (c.kind == LandContactKind::moving_stopped && !hostile(a, b)) {
            const auto mover = a.moving ? x : y, stopped = a.moving ? y : x;
            if (!infantry_passing_walker(bodies_[mover], bodies_[stopped])) {
                if (push(c, stopped, mover)) { c.state = LandContactState::infantry_push; return; }
                if (c.search_succeeded) { c.state = LandContactState::resolved; release(c); return; }
            }
        }
        // WLPA-57: after path-around and push fail, two soft classes go to repulsion (the mover walks on and the soldiers
        // steer); only a harder pair retries at zero speed. A hostile soft pair does not (#6062): the mover would walk on
        // through the enemy body it may not push, so it retries and its move ends in front of it (WLPA-97). Retail never
        // uses repulsion when the move ends on the idle body (truncate, path-around, push, else retry at zero speed); the
        // soft fallthrough is the remake's, and it is kept only for friendly and neutral pairs.
        if (soft_pair && c.kind == LandContactKind::moving_stopped && !hostile(a, b)) {
            c.state = LandContactState::repulsion;
            c.first_stopped = false; c.second_stopped = false;
            return;
        }
        c.state = LandContactState::unresolvable;
        c.first_stopped = true; c.second_stopped = true;
        if (failed(c)) exhaust(c, x, y);
    };

    for (std::size_t i = 0; i < state_.contacts.size(); ++i) {
        auto& c = state_.contacts[i];
        const auto& observation = contact_observations_[i];
        // A row whose participant is no longer a body (a retired pad, FD-82) has no observation; its service resolves it.
        if (c.second && c.kind != observation.kind && body_index(c.first) < body_count && body_index(c.second) < body_count) {
            // Two idle bodies that could not be pushed apart keep the terminal rung, and their kind, while other pushes shift
            // them about: neither has an order that could need the way.
            const bool idle_pair = c.state == LandContactState::no_action && c.kind == LandContactKind::stopped_stopped
                && !own_order(bodies_[body_index(c.first)]) && !own_order(bodies_[body_index(c.second)]);
            if (!idle_pair) c.kind = observation.kind;
            // WLPA-97: no_action is only for two moving bodies; a pair that is no longer moving/moving starts again (the
            // failed attempt is kept, so its next failure takes the terminal rung and an idle body is never walked through).
            if (!c.installed && (c.state != LandContactState::no_action || (c.kind != LandContactKind::moving_moving && !idle_pair))) {
                // A live subtype change gets its new dispatcher without discarding pair identity or
                // the quota ledger. It is a new maneuver qualification, not elapsed-time recovery. WLPA-97: a failed
                // attempt is kept (a subtype change is no progress), and a terminal row stays terminal while the pair meets.
                c.state = LandContactState::initial; c.search = LandContactSearch::none;
                c.first_stopped = false; c.second_stopped = false;
                c.first_speed_limit.reset(); c.second_speed_limit.reset();
                c.deadlock_remaining = 30; c.recorded_member = 0;
                c.retry_remaining = land_contact_retry_visits;
            }
        }
        if (c.second) c.score = observation.score;
    }
    contact_order_.clear();
    for (std::size_t i = 0; i < state_.contacts.size(); ++i) {
        auto& c = state_.contacts[i];
        bool soft_row = false;
        if (c.kind == LandContactKind::moving_moving && c.second) {
            const auto first = body_index(c.first), second = body_index(c.second);
            soft_row = first < body_count && second < body_count && soft_opposed(bodies_[first], bodies_[second], straggler_repulsion_);
        }
        const bool maneuver = contact_observations_[i].maneuver && !soft_row;
        const bool needs_path = (c.kind == LandContactKind::terrain
                && (c.state == LandContactState::initial || c.state == LandContactState::unresolvable))
            || c.kind == LandContactKind::moving_stopped
            || (c.kind == LandContactKind::moving_moving && c.state == LandContactState::initial && maneuver)
            || (c.kind == LandContactKind::moving_moving && c.state == LandContactState::unresolvable)
            || (c.kind == LandContactKind::stopped_stopped && !c.installed
                && (c.state == LandContactState::initial || (c.state == LandContactState::retry_later && c.retry_remaining == 0)))
            || (c.retry_failed && c.retry_remaining == 0);
        if (needs_path) contact_order_.push_back(i);
        else service(c, true);
        if (!service_valid) return overflow();
    }
    std::sort(contact_order_.begin(), contact_order_.end(), [&](auto x, auto y) {
        const auto& a = state_.contacts[x]; const auto& b = state_.contacts[y];
        return std::tuple{a.score, a.first, a.second} < std::tuple{b.score, b.first, b.second};
    });
    for (const auto i : contact_order_) {
        service(state_.contacts[i], state_.contact_complexity < settings.complexity_quota);
        if (!service_valid) return overflow();
    }
    for (auto& c : state_.contacts) if (c.state == LandContactState::resolved) release(c);
    std::erase_if(state_.contacts, [](const auto& c) { return c.state == LandContactState::resolved; });

    refresh_bodies();
    for (const auto& body : bodies_) if (!body.valid) return overflow();
    if (!reference_pair_scans_) {
        core::tick_profile::Scope phase("land-contact-index");
        // The longer sweep of LC-110 only while a crusher walks, and only for the bodies such a pair can hold.
        const auto policy_of = [this](const Body& body) {
            return !body.pad && body.holder < crush_policy_.size() ? crush_policy_[body.holder] : CrushPolicy{};
        };
        const bool crusher_walks = std::any_of(bodies_.begin(), bodies_.end(),
            [&](const Body& body) { return body.active && policy_of(body).crusher; });
        struct PredictContext {
            const LandOccupancy& grid; const decltype(predict)& prediction_fn; const LandContactSettings& crusher;
            const decltype(policy_of)& policy; bool crusher_walks;
        } prediction{grid, predict, crusher_settings, policy_of, crusher_walks};
        auto prepared = land_phase(executor, "land-member-proposals", tick_partition_count,
            [this, &prediction](std::size_t partition) {
                const auto range = partition_range(partition, bodies_.size());
                const auto occupations = prediction.grid.occupations();
                for (auto b = range.begin; b < range.end; ++b) {
                    const auto& body = bodies_[b];
                    // A container holds no occupation of its own; its soldiers do.
                    bool present = !body.terrain_only;
                    if (!body.container && !body.pad) {
                        const auto object = state_.members[body.member].object;
                        const auto at = std::lower_bound(occupations.begin(), occupations.end(), object,
                            [](const auto& o, EntityId id) { return o.object < id; });
                        present = at != occupations.end() && at->object == object;
                    }
                    Arithmetic a;
                    const auto policy = prediction.policy(body);
                    const bool longer = prediction.crusher_walks && (policy.crusher || policy.scatters);
                    const auto end = prediction.prediction_fn(a, body, longer ? prediction.crusher : state_.contact_settings);
                    // The scratch index needs the union of the sweeps; exact pair policy above uses the same prediction.
                    neighbours_.bodies[b] = {body.position, end, body.radius, present, a.valid};
                }
            });
        if (!prepared) return prepared;
        // Late service can install a temporary route, so refresh prediction bounds here
        // rather than reusing the earlier movement sweep. Both use the same retained index.
        core::tick_profile::Scope build("land-contact-index-build");
        neighbours_.build(grid.terrain().spacing());
    }
    const bool indexed = !reference_pair_scans_ && neighbours_.safe();
    // Per-body discovery reads only committed occupancy and writes disjoint retained scratch lists.
    // New contacts are not serviced until the next late invocation (LR1-09).
    struct DiscoveryContext {
        const LandOccupancy& grid; const LandContactSettings& settings; bool indexed; const decltype(meets)& collision_test;
        const decltype(body_gap)& gap;
    } discovery{grid, settings, indexed, meets, body_gap};
    auto result = land_phase(executor, "land-member-proposals", tick_partition_count,
        [this, &discovery](std::size_t partition) {
        const auto& occupancy = discovery.grid;
        const auto& profile = discovery.settings;
        const auto range = partition_range(partition, bodies_.size());
        for (auto rank = range.begin; rank < range.end; ++rank) {
            const auto& a = bodies_[rank];
            auto& found = discovered_[rank]; found.clear();
            Arithmetic arithmetic;
            if (!a.pad) {
                const auto& s = state_.squads[a.squad];
                if (a.container ? s.terrain_blocked : state_.members[a.member].terrain_blocked) {
                    LandContact c; c.first = a.object;
                    c.terrain_target = a.container ? s.terrain_target : state_.members[a.member].terrain_target;
                    found.push_back(c);
                }
            }
            const auto visit = [&](std::size_t j) {
                if (j >= bodies_.size() || bodies_[j].object <= a.object) return;
                const auto& b = bodies_[j];
                // LE-OCCUPY: a pad only ever meets a moving body; an idle body beside a pad has nothing to resolve (project
                // choice: nothing authored says an idle body must leave a pad, and the pad cannot be pushed away).
                if ((a.pad || b.pad) && !a.moving && !b.moving) return;
                if (!discovery.collision_test(arithmetic, a, b, profile, Prediction::discovery)) return;
                LandContact c; c.first = a.object; c.second = b.object;
                c.kind = a.moving && b.moving ? LandContactKind::moving_moving
                    : a.moving || b.moving ? LandContactKind::moving_stopped : LandContactKind::stopped_stopped;
                c.score = arithmetic.length(arithmetic.sub(a.position, b.position));
                c.first_progress = a.progress; c.second_progress = b.progress;
                c.terrain_target = {discovery.gap(arithmetic, a), discovery.gap(arithmetic, b)};
                found.push_back(c);
            };
            // WLPA-97: a pair the sweep held in the latest step always has a row, even where the prediction misses it.
            if (const auto blocker = pair_blocker_[rank]; blocker) {
                const auto j = body_index(blocker);
                if (j < bodies_.size()) {
                    const auto& b = bodies_[j];
                    LandContact c;
                    c.first = std::min(a.object, b.object); c.second = std::max(a.object, b.object);
                    c.kind = a.moving && b.moving ? LandContactKind::moving_moving
                        : a.moving || b.moving ? LandContactKind::moving_stopped : LandContactKind::stopped_stopped;
                    c.score = arithmetic.length(arithmetic.sub(a.position, b.position));
                    const auto& low = a.object < b.object ? a : b; const auto& high = a.object < b.object ? b : a;
                    c.first_progress = low.progress; c.second_progress = high.progress;
                    c.terrain_target = {discovery.gap(arithmetic, low), discovery.gap(arithmetic, high)};
                    found.push_back(c);
                }
            }
            if (discovery.indexed) {
                auto& candidates = neighbour_candidates_[rank];
                neighbours_.query(rank, candidates);
                for (const auto candidate : candidates) visit(candidate);
            } else {
                const auto occupied = [&](const Body& body) {
                    if (body.container || body.pad) return true;
                    const auto object = state_.members[body.member].object;
                    const auto at = std::lower_bound(occupancy.occupations().begin(), occupancy.occupations().end(), object,
                        [](const auto& o, EntityId id) { return o.object < id; });
                    return at != occupancy.occupations().end() && at->object == object;
                };
                for (std::size_t j = rank + 1; j < bodies_.size(); ++j) if (occupied(bodies_[j])) visit(j);
            }
            discovery_valid_[rank] = arithmetic.valid ? 1 : 0;
        }
    });
    if (!result) return result;
    for (const auto valid : discovery_valid_) if (!valid) return overflow();
    for (std::size_t rank = 0; rank < bodies_.size(); ++rank) for (const auto& c : discovered_[rank]) {
        const auto at = std::lower_bound(state_.contacts.begin(), state_.contacts.end(), key(c),
            [](const auto& entry, const auto& value) { return key(entry) < value; });
        if (at == state_.contacts.end() || key(*at) != key(c)) state_.contacts.insert(at, c);
    }
    bind_fleeing(state_, fleeing_speed_); // LC-112: runs that began or ended in this service
    state_.contacts_serviced = true; state_.last_contact_frame = frame;
    return core::Result<void>::success();
}
} // namespace eawr::sim::tactical
