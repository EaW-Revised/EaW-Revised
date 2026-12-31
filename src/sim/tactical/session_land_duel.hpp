#pragma once

#include "motion_internal.hpp"
#include "eawr/sim/math/trig.hpp"
#include "session_land_formation.hpp"
#include "session_land_garrison.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace eawr::sim::tactical::session_detail {

inline const LandMovingMember* duel_body(const LandSession& land, EntityId id) {
    const auto members = land.movement.members();
    const auto found = std::lower_bound(members.begin(), members.end(), id,
        [](const auto& member, EntityId key) { return member.object < key; });
    return found == members.end() || found->object != id ? nullptr : &*found;
}

inline void release_lost_duels(LandSession& land, const std::vector<LiveUnit>& live) {
    std::erase_if(land.duels, [&](const LandDuel& pair) {
        for (std::size_t side = 0; side < 2; ++side) {
            const auto* unit = land_live_unit(live, pair.bodies[side]);
            if (!unit || !unit->durability || unit->durability->hull <= math::Fixed{}
                || unit->state.type_id != land.content.duels[pair.rule].types[side]
                || !duel_body(land, pair.bodies[side])) return true;
        }
        return false;
    });
}

// LDU-04, LR7-18. The first destruction ends the duel. Death events are
// appended in impact order, even when neither hero survives the tick.
[[nodiscard]] inline std::vector<LandDuelWin> land_duel_wins(const LandSession& land, const std::vector<LiveUnit>& live,
    const std::vector<Event>& events) {
    std::vector<LandDuelWin> wins;
    for (const auto& pair : land.duels) {
        const auto death = [&](const EntityId body) {
            return std::find_if(events.begin(), events.end(),
                [&](const Event& event) { return event.kind == EventKind::unit_destroyed && event.unit == body; });
        };
        const auto first = death(pair.bodies[0]);
        const auto second = death(pair.bodies[1]);
        if (first == events.end() && second == events.end()) continue;
        const std::size_t winner = first < second ? 1 : 0;
        const auto& types = land.content.duels[pair.rule].types;
        if (first == events.end() || second == events.end()) {
            const auto* survivor = land_live_unit(live, pair.bodies[winner]);
            if (!survivor || survivor->state.type_id != types[winner]) continue;
        }
        wins.push_back({pair.bodies[winner], pair.bodies[1 - winner], types[winner], types[1 - winner]});
    }
    return wins;
}

// LR1-02, LR7-23. U-R7-02: assume the first admission check is at tick zero.
inline core::Result<void> land_duel_prefix(const auto& session, LandSession& land,
    std::vector<LiveUnit>& live, const PartitionExecutor& executor) {
    using math::Fixed;
    using motion_detail::whole;
    const auto tick = session.completed_tick;
    land.attack_hits.clear();
    land.movement.begin_duel_frame();
    if (land.content.duels.empty()) return core::Result<void>::success();
    release_lost_duels(land, live);
    const auto squads = land.movement.squads();
    motion_detail::Calc calc;
    if (tick % 15 == 0) {
        const auto members = land.movement.members();
        const auto& roster = std::as_const(live);
        const auto& targets = std::as_const(land.combat_state.targets);
        struct Candidate { EntityId body, root, target; TypeId type; std::size_t squad; };
        std::array<std::vector<Candidate>, tick_partition_count> candidates;
        const auto phase = executor.execute_phase("land-duel-candidates", tick_partition_count, [&](std::size_t part) {
            const auto range = partition_range(part, members.size());
            for (auto i = range.begin; i < range.end; ++i) {
                const auto& member = members[i];
                const auto root = squads[member.squad].object;
                const auto* unit = land_live_unit(roster, member.object);
                if (!unit || !unit->durability || unit->durability->hull <= Fixed{}
                    || !land.movement.single_body(member.squad) || land.duel(root)
                    || land.garrison_entries.contains(root) || land_squad_jumping(land, member.squad)) continue;
                const auto type = unit->state.type_id;
                if (std::none_of(land.content.duels.begin(), land.content.duels.end(),
                        [type](const auto& rule) { return rule.types[0] == type || rule.types[1] == type; })) continue;
                candidates[part].push_back({member.object, root, targets.at(root).first, type, member.squad});
            }
        });
        if (!phase) return core::Result<void>::failure(phase.error());
        // LR7-03. Resolve competing reservations in database and then member order.
        std::vector<Candidate> pool;
        for (const auto& part : candidates) pool.insert(pool.end(), part.begin(), part.end());
        for (std::size_t index = 0; index < land.content.duels.size(); ++index) {
            const auto& rule = land.content.duels[index];
            for (const auto& left : pool) {
                if (left.type != rule.types[0] || land.duel(left.root)) continue;
                for (const auto& right : pool) {
                    if (right.type != rule.types[1] || left.root == right.root || land.duel(right.root)) continue;
                    const auto accepts = [&](const Candidate& a, const Candidate& b) {
                        if (!a.target || a.target == b.root) return true;
                        const auto* opponent = land_live_unit(roster, a.target);
                        return opponent && opponent->state.type_id == b.type;
                    };
                    if (!accepts(left, right) || !accepts(right, left)) continue;
                    const auto* first = land_live_unit(roster, left.body);
                    const auto* second = land_live_unit(roster, right.body);
                    if (!session.is_hostile_to(first->state.owner, second->state.owner)) continue;
                    const auto x = duel_body(land, left.body)->position;
                    const auto y = duel_body(land, right.body)->position;
                    const auto distance = calc.length(calc.sub(x.x, y.x), calc.sub(x.y, y.y));
                    if (distance > rule.range) continue;
                    LandDuel pair;
                    pair.rule = static_cast<std::uint32_t>(index);
                    pair.bodies = {left.body, right.body};
                    pair.roots = {left.root, right.root};
                    pair.health = {first->durability->hull, second->durability->hull};
                    const auto mid = calc.div(calc.add(x.x, y.x), whole(2));
                    const auto row = calc.div(calc.add(x.y, y.y), whole(2));
                    const auto offset = calc.div(rule.spacing, whole(x.x < mid ? -2 : 2));
                    pair.goals[0] = {calc.add(mid, offset), row};
                    pair.goals[1] = {calc.sub(mid, offset), row};
                    pair.starts = {x, y};
                    const bool close = distance < rule.spacing && calc.sub(calc.mul(rule.spacing, rule.spacing),
                        calc.mul(distance, distance)) > Fixed::from_raw(Fixed::scale / 2);
                    bool direct = true;
                    for (std::size_t i = 0; i < 2; ++i) {
                        const auto id = pair.roots[i];
                        const auto squad = i ? right.squad : left.squad;
                        release_land_formation_member(land, id);
                        land.searches.erase(id);
                        static_cast<void>(land.movement.drop_order(squad));
                        static_cast<void>(land.movement.set_formation(squad, 0, {}));
                        land.combat_state.targets.at(id).first = invalid_entity_id;
                        for (auto object : {id, pair.bodies[i]}) land_live_unit(live, object)->state.order = {};
                        auto& request = land.requests.at(id);
                        request.start = pair.starts[i];
                        request.end = pair.goals[i];
                        const auto& member = *duel_body(land, pair.bodies[i]);
                        pair.facings[i] = member.facing;
                        const auto speed = member.speed_limit();
                        direct &= speed > Fixed{} && land_segment_admitted(land.occupancy, request.start, request.end,
                            request.radius, request.mask, request.occupation_width);
                    }
                    pair.travel = close ? duel_close_ticks : duel_direct_ticks;
                    if (!direct) {
                        pair.travel = 0;
                        for (const auto id : pair.roots) {
                            const auto& request = land.requests.at(id);
                            if (request.start != request.end)
                                land.searches.emplace(id, LandPathService::begin(land.occupancy, land.arena, request));
                        }
                    }
                    land.duels.push_back(pair);
                    break;
                }
            }
        }
    }

    // Sparse ordered commit. Locks are derived from membership, never borrowed from another ability.
    for (auto& pair : land.duels) {
        const auto& rule = land.content.duels[pair.rule];
        bool choose = pair.outcome == 3;
        if (choose) {
            bool waiting = false;
            for (auto body : pair.bodies) {
                const auto& squad = squads[duel_body(land, body)->squad];
                waiting |= land.searches.contains(squad.object) || squad.order == LandMoveOrder::following
                    || squad.order == LandMoveOrder::yielded || squad.order == LandMoveOrder::recovering;
            }
            if (waiting) continue;
            // LR7-10/11. Only correct residual spacing once both path followers stop.
            if (!pair.travel) {
                for (std::size_t i = 0; i < 2; ++i) {
                    const auto& member = *duel_body(land, pair.bodies[i]);
                    pair.starts[i] = member.position;
                    pair.facings[i] = member.facing;
                }
                const auto delta = calc.length(calc.sub(pair.starts[0].x, pair.starts[1].x),
                    calc.sub(pair.starts[0].y, pair.starts[1].y));
                pair.correcting = calc.abs(calc.sub(calc.mul(delta, delta), calc.mul(rule.spacing, rule.spacing)))
                    > Fixed::from_raw(Fixed::scale / 2);
                pair.travel = pair.correcting ? duel_correction_steps : 1;
            }
            if (pair.advanced < pair.travel) ++pair.advanced;
            // The three clear approaches have fifteen even poses regardless of distance: the original starts at full
            // stride and does not accelerate from rest (LR7-33).
            // A close pair walks first. Its 15 velocity samples rise from 1 to 8
            // and back to 1 (64 increments), then both bodies stop before the slide.
            const bool close_walk = pair.travel == duel_close_ticks;
            const bool walking = close_walk || pair.travel == duel_direct_ticks;
            const auto step = walking ? std::clamp(pair.advanced, duel_start_delay, duel_direct_ticks) - duel_start_delay
                                      : pair.advanced;
            const auto t = calc.div(whole(step), whole(walking ? duel_walk_steps : pair.travel));
            const auto lerp = [&](Fixed from, Fixed to) { return calc.add(from, calc.mul(t, calc.sub(to, from))); };
            for (std::size_t i = 0; i < 2; ++i) {
                const auto& member = *duel_body(land, pair.bodies[i]);
                const auto& from = pair.starts[i];
                const auto& to = pair.goals[i];
                math::Vec2 point{lerp(from.x, to.x), lerp(from.y, to.y)};
                if (close_walk) {
                    const auto dx = calc.sub(to.x, from.x), dy = calc.sub(to.y, from.y);
                    const auto length = calc.length(dx, dy);
                    const auto rate = whole(logical_frames_per_second);
                    // Estimate the stop within one walking stride of the goal.
                    const auto stride = calc.div(member.speed_limit(), rate);
                    const auto ramp = calc.div(member.profile.acceleration, calc.mul(rate, rate));
                    const auto peak = std::min(stride, calc.mul(whole(8), ramp));
                    const auto reach = std::min(calc.mul(whole(8), peak), std::max(Fixed{}, calc.sub(length, stride)));
                    const auto n = step <= 8 ? step : duel_walk_steps - step;
                    const auto triangle = n * (n + 1) / 2;
                    const auto progress = calc.div(whole(step <= 8 ? triangle : 64 - triangle), whole(64));
                    const auto fraction = length > Fixed{} ? calc.mul(progress, calc.div(reach, length)) : Fixed{};
                    point = {calc.add(from.x, calc.mul(dx, fraction)), calc.add(from.y, calc.mul(dy, fraction))};
                }
                const auto end = to.x < pair.goals[1-i].x ? Fixed{} : Fixed::from_raw(Fixed::scale / 2);
                auto facing = math::wrap_turn(calc.add(pair.facings[i],
                    calc.mul(t, math::wrap_turn(calc.sub(end, pair.facings[i])))));
                const auto speed = pair.correcting || pair.advanced == pair.travel ? Fixed{}
                    : calc.mul(whole(logical_frames_per_second),
                        calc.length(calc.sub(point.x, member.position.x), calc.sub(point.y, member.position.y)));
                if (close_walk) facing = member.facing;
                if (speed > Fixed{}) {
                    const auto heading = math::atan2_turn(calc.sub(to.y, from.y), calc.sub(to.x, from.x));
                    if (!heading) return core::Result<void>::failure(heading.error());
                    facing = heading.value();
                }
                land.movement.align_duelist(member.squad, point, facing, speed);
            }
            if (pair.advanced < pair.travel) continue;
            if (close_walk) {
                // Capture the actual stopped poses on the next service, just as
                // for a completed path search. No other movement is unlocked.
                pair.travel = pair.advanced = 0;
                continue;
            }
            if (pair.settled < duel_settle_ticks) { ++pair.settled; continue; }
        } else {
            for (const auto id : pair.bodies) {
                const auto& member = *duel_body(land, id);
                land.movement.align_duelist(member.squad, member.position, member.facing, Fixed{});
            }
            const auto& clip = rule.exchanges[pair.outcome][pair.variant];
            const auto progress = calc.mul(whole(++pair.elapsed), clip.fps);
            const auto end = calc.mul(whole(clip.frames), whole(logical_frames_per_second));
            if (!pair.hit && pair.outcome < 2 && calc.mul(progress, whole(5)) >= calc.mul(end, whole(4))) {
                const auto loser = 1U - pair.outcome;
                const auto base = calc.add(calc.mul(pair.health[loser], rule.percentage), rule.amount);
                const auto value = calc.mul(base, rule.multipliers[pair.outcome]);
                const auto amount = whole(calc.add(value, Fixed::from_raw(Fixed::scale / 2)).raw() / Fixed::scale);
                const auto* winner = land_live_unit(live, pair.bodies[pair.outcome]);
                Hit hit{amount};
                hit.source = winner->state.entity_id;
                if (amount > Fixed{}) land.attack_hits.push_back({pair.bodies[loser], winner->state.owner, amount, hit});
                pair.hit = true;
            }
            choose = progress >= end;
        }
        if (!choose) continue;
        constexpr std::uint32_t duel_slot = 0xfffe0019U;
        CombatRandom random(session.setup.seed, tick, pair.bodies[0], duel_slot);
        auto weights = rule.weights;
        if (pair.outcome < 3) weights[pair.outcome] = {};
        const auto total = calc.add(calc.add(weights[0], weights[1]), weights[2]);
        if (total <= Fixed{}) continue;
        auto draw = random.uniform(0, static_cast<std::uint32_t>(total.raw() - 1));
        for (std::uint32_t i = 0; i < 3; ++i) {
            const auto weight = static_cast<std::uint32_t>(weights[i].raw());
            if (draw >= weight) { draw -= weight; continue; }
            pair.outcome = i;
            pair.variant = random.uniform(0, static_cast<std::uint32_t>(rule.exchanges[i].size() - 1));
            pair.elapsed = 0;
            pair.hit = false;
            break;
        }
    }
    if (!calc.ok()) return core::Result<void>::failure(calc.error("land duel"));
    return core::Result<void>::success();
}

} // namespace eawr::sim::tactical::session_detail
