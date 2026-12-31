// #5163 (measurement): how often does a land move order end where the player clicked, and why not when it does not.
//
// On the first stock two-player land map that names Naboo (Empire against the next lobby faction) the run issues move orders
// for the squads of player 1: single squads, group selections (infantry, vehicles, everything), re-orders while walking and a
// whole army sent out at once, to open ground, beside empty and built pads, beside terrain edges, onto blocked ground and
// across the map. Each order runs in a fresh session. For every ordered squad the run records the clicked point, the point the
// route actually ends at (the end of the installed path), where the squad stood after it settled, and the cause when those differ:
// a refusal at the order, a search without a route, a destination moved by the placement rules (and what stands at the click),
// or a squad that stopped on its way (the contact it stood in). The per-cause table goes to stdout and to the file named by
// EAWR_LS_MEASURE_OUT. The run only measures: it reports failure rates and never fails on them.
#include "eawr/skirmish/land_content.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/core/text.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/land_movement.hpp"
#include "eawr/sim/tactical/land_placement.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/scene/scene.hpp"
#include "land_path_battery_cases.hpp"
#include "../support/check.hpp"
#include "../support/env.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <initializer_list>
#include <iterator>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace eawr;
using namespace sim::tactical;
using sim::math::Fixed;
using sim::math::Vec2;
using sim::EntityId;

testing::Checker checks;
std::set<std::string> g_only; // manual runs: only the named scenarios (the goal draws are unchanged)
bool g_sample{};              // --sample: the short regression run with thresholds (pre-built base off, legal clicks only)
void expect(const bool ok, const std::string& message) { checks.check(ok, message.c_str(), std::cerr); }
template<class T> T take(core::Result<T> value) {
    if (!value) throw std::runtime_error(value.error().code + ": " + value.error().message);
    return std::move(value).value();
}
void must(core::Result<void> value) { if (!value) throw std::runtime_error(value.error().code + ": " + value.error().message); }

double real(const Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); }
Fixed fixed_of(const double value) { return Fixed::from_raw(static_cast<std::int64_t>(std::llround(value * static_cast<double>(Fixed::scale)))); }
double planar(const Vec2 a, const Vec2 b) {
    const auto dx = real(a.x) - real(b.x), dy = real(a.y) - real(b.y);
    return std::sqrt(dx * dx + dy * dy);
}

struct Prepared {
    skirmish::Fixture fixture;
    units::UnitTables tables;
    skirmish::LandStartInputs inputs;
    skirmish::LandStart land;
};

// A small deterministic generator for the goal picks (the run is a fixed experiment).
struct MRng {
    std::uint64_t state;
    std::uint32_t next() { state = state * 6364136223846793005ULL + 1442695040888963407ULL; return static_cast<std::uint32_t>(state >> 33); }
    double unit() { return static_cast<double>(next()) / 2147483648.0; }
};

struct MSquad {
    EntityId id{};
    std::string type, kind;
    std::uint32_t mask{};
    Vec2 position{};
    bool generic{};
};

struct MIssue {
    std::uint64_t tick{};
    std::vector<EntityId> ids;
    Vec2 goal{};
    std::string category, selection;
    bool legal_point{}, clear_point{};
    std::string goal_class; // what stands at the click (open, near_obstacle, blocked_terrain, pad_body, dynamic_block, zone_disconnected)
};

struct MTrack {
    std::size_t issue{}; // the last issue that named the squad
    Vec2 start{}, last{}, placed{}, final_position{};
    bool installed{}, refused{}, no_route{}, had_route{};
    Vec2 prev_end{};
    std::uint64_t installed_tick{}, last_move_tick{};
    double moved{};
    LandMoveOrder end_order{LandMoveOrder::idle};
    double path_length{};
    std::size_t path_nodes{};
    std::uint64_t blocked_ticks{};
    bool still_walking{};
    double slot{}, extent{};
    std::string contact;
};

struct MOutcome {
    std::size_t issue{};
    EntityId squad{};
    std::string type, kind, cause, klass; // klass: ok | ok_adjusted | fail
    double d_goal_final{}, d_goal_placed{}, d_placed_final{}, moved{}, tolerance{};
    std::uint64_t latency{}, tick_settled{};
    std::string contact;
    bool final_admitted{}, stopped{};
    double path_length{};
    std::size_t path_nodes{};
    std::uint64_t last_motion{}, blocked_ticks{};
    Vec2 start{}, end{};
    double nearest_member_to_goal{std::numeric_limits<double>::infinity()};
};

// Is `point` inside the oriented box of a pad body.
bool inside_pad(const LandPadBody& pad, const Vec2 point) {
    const auto turns = real(pad.facing);
    const auto angle = -2.0 * 3.14159265358979323846 * turns;
    const auto dx = real(point.x) - real(pad.position.x), dy = real(point.y) - real(pad.position.y);
    const auto x = dx * std::cos(angle) - dy * std::sin(angle), y = dx * std::sin(angle) + dy * std::cos(angle);
    return std::abs(x) <= real(pad.half_x) && std::abs(y) <= real(pad.half_y);
}

std::string order_name(const LandMoveOrder order) {
    switch (order) {
    case LandMoveOrder::idle: return "idle";
    case LandMoveOrder::following: return "following";
    case LandMoveOrder::yielded: return "yielded";
    case LandMoveOrder::recovering: return "recovering";
    case LandMoveOrder::dropped: return "dropped";
    case LandMoveOrder::reached: return "reached";
    }
    return "?";
}
std::string contact_state_name(const LandContactState state) {
    static const char* const names[] = {"initial", "resolving", "resolved", "unresolvable", "retry_later", "path_around", "repulsion",
        "existing_path", "no_action", "attack", "pass", "follower_speed", "infantry_push", "same_direction_speed", "offset_exchange",
        "deadlocked", "recovery"};
    const auto index = static_cast<std::size_t>(state);
    return index < std::size(names) ? names[index] : "?";
}
std::string contact_kind_name(const LandContactKind kind) {
    static const char* const names[] = {"terrain", "stopped_stopped", "moving_stopped", "moving_moving"};
    const auto index = static_cast<std::size_t>(kind);
    return index < std::size(names) ? names[index] : "?";
}

// What the click stands on, from the session before the order (static terrain, the pad bodies, then the dynamic occupancy).
std::string classify_goal(const TacticalSession& session, const std::uint32_t mask, const Vec2 start, const Vec2 goal, bool& legal, bool& clear) {
    const auto* occupancy = session.land_occupancy();
    const auto* movement = session.land_movement();
    legal = clear = false;
    if (!occupancy || !movement) return "unknown";
    const auto& terrain = occupancy->terrain();
    const auto column = land_cell_of(goal.x, terrain.spacing(), terrain.width()), row = land_cell_of(goal.y, terrain.spacing(), terrain.height());
    if (!column || !row) return "outside_map";
    if (!terrain.admits(*column, *row, mask)) return "blocked_terrain";
    for (const auto& pad : movement->pads())
        if (inside_pad(pad, goal)) return "pad_body";
    if (!occupancy->admits(*column, *row, mask)) return "dynamic_block";
    legal = true;
    clear = true;
    for (int dy = -1; dy <= 1 && clear; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            const auto cx = static_cast<std::int64_t>(*column) + dx, cy = static_cast<std::int64_t>(*row) + dy;
            if (cx < 0 || cy < 0 || cx >= static_cast<std::int64_t>(terrain.width()) || cy >= static_cast<std::int64_t>(terrain.height())
                || !terrain.admits(static_cast<std::uint32_t>(cx), static_cast<std::uint32_t>(cy), mask)) { clear = false; break; }
        }
    const auto zones = LandZones::build(*occupancy, mask);
    const auto from_x = land_cell_of(start.x, terrain.spacing(), terrain.width()), from_y = land_cell_of(start.y, terrain.spacing(), terrain.height());
    if (from_x && from_y && zones.zone_of(*from_y * terrain.width() + *from_x) != 0
        && !zones.connected(*from_y * terrain.width() + *from_x, *row * terrain.width() + *column)) return "zone_disconnected";
    return clear ? "open_clear" : "near_obstacle";
}

struct MScenario {
    std::string name;
    std::vector<MIssue> issues;
};

struct MRun {
    std::vector<MOutcome> outcomes;
    std::vector<MIssue> issues;
    double nearest_own_member_to_goal{std::numeric_limits<double>::infinity()};
};

double nearest_player_one_member(const TacticalSession& session, Vec2 goal) {
    const auto& movement = *session.land_movement();
    double nearest = std::numeric_limits<double>::infinity();
    for (const auto& member : movement.members()) {
        const auto root = session.unit_state(movement.squads()[member.squad].object);
        if (root && root->owner == 1) nearest = std::min(nearest, planar(member.position, goal));
    }
    return nearest;
}

MRun run_scenario(const Prepared& prepared, const sim::PartitionExecutor& executor, const MScenario& scenario,
    const std::uint64_t cap, const bool finish_on_settle = true) {
    auto session = take(TacticalSession::create(prepared.land.start.setup, prepared.land.content));
    const auto* movement = session.land_movement();
    std::map<EntityId, MTrack> tracks;
    std::vector<MIssue> issues = scenario.issues;
    std::uint64_t sequence = 1, tick = 0;
    const auto owner_of = [&](const EntityId id) -> std::optional<std::int64_t> {
        if (const auto unit = session.unit_state(id)) return static_cast<std::int64_t>(unit->owner);
        return std::nullopt;
    };
    for (std::uint64_t at = 0; at < cap; ++at, ++tick) {
        for (std::size_t i = 0; i < issues.size(); ++i) {
            if (issues[i].tick != tick) continue;
            PlayerCommand command{{tick, 1, sequence++}, issues[i].ids, MovePayload{{issues[i].goal.x, issues[i].goal.y, {}}}};
            must(session.submit(command));
            for (const auto id : issues[i].ids) {
                auto& track = tracks[id];
                track = {};
                track.issue = i;
                for (const auto& row : movement->squads())
                    if (row.object == id) {
                        track.start = track.last = row.position;
                        // A re-order meets the old route: the new one is installed when the route's end changes.
                        if (row.order == LandMoveOrder::following && !row.path.nodes.empty()) { track.had_route = true; track.prev_end = row.path.nodes.back(); }
                    }
                track.last_move_tick = tick;
            }
            // Classify the click with the lead's class and the state the order meets.
            const auto lead = issues[i].ids.front();
            std::uint32_t mask = 0;
            for (const auto& member : movement->members()) {
                const auto& squads = movement->squads();
                if (member.squad < squads.size() && squads[member.squad].object == lead) { mask = member.mask; break; }
            }
            issues[i].goal_class = classify_goal(session, mask, tracks[lead].start, issues[i].goal, issues[i].legal_point, issues[i].clear_point);
        }
        const auto result = take(session.step(executor));
        // Diagnostics of this tick belong to the issues executed at it (a refusal) or to the searches still pending (no route).
        for (const auto& diagnostic : result.diagnostics) {
            const bool refusal = diagnostic.message.find("no legal destination") != std::string::npos;
            const bool noroute = diagnostic.message.find("without a route") != std::string::npos;
            if (!refusal && !noroute) continue;
            for (std::size_t i = 0; i < issues.size(); ++i) {
                const bool executed_now = issues[i].tick == tick;
                for (const auto id : issues[i].ids) {
                    auto it = tracks.find(id);
                    if (it == tracks.end() || it->second.issue != i || it->second.installed || it->second.refused || it->second.no_route) continue;
                    if (refusal && executed_now) it->second.refused = true;
                    else if (noroute && (issues[i].tick < tick || (executed_now && scenario.name == "battery"))) {
                        // Each battery session has one order and can fail its search on the issue tick.
                        it->second.no_route = true;
                    }
                }
            }
        }
        for (const auto& row : movement->squads()) {
            auto it = tracks.find(row.object);
            if (it == tracks.end()) continue;
            auto& track = it->second;
            const auto step_moved = planar(row.position, track.last);
            if (step_moved > 0.01) { track.last_move_tick = tick; track.moved += step_moved; }
            track.last = row.position;
            track.final_position = row.position;
            track.end_order = row.order;
            if (row.terrain_blocked) ++track.blocked_ticks;
            track.slot = std::sqrt(real(row.formation_slot.x) * real(row.formation_slot.x) + real(row.formation_slot.y) * real(row.formation_slot.y));
            track.extent = real(row.formation_length) + real(row.jiggle);
            if (!track.installed && row.order == LandMoveOrder::following && !row.path.nodes.empty()
                && row.path.status == LandPathStatus::found && tick >= issues[track.issue].tick
                && (!track.had_route || planar(row.path.nodes.back(), track.prev_end) > 0.5)) {
                track.installed = true;
                track.installed_tick = tick;
                track.placed = row.path.nodes.back();
                track.path_length = real(row.path.length);
                track.path_nodes = row.path.nodes.size();
            }
            if (track.installed && row.order == LandMoveOrder::following && !row.path.nodes.empty()
                && planar(row.path.nodes.back(), track.placed) > 1.0 && tick > track.installed_tick) track.placed = row.path.nodes.back();
        }
        // Settled: every ordered squad is out of the last issue's wait, idle for 120 ticks (or never installed within 600 ticks).
        bool settled = tick >= 120;
        const auto last_issue_tick = issues.empty() ? std::uint64_t{0} : std::max_element(issues.begin(), issues.end(),
            [](const MIssue& a, const MIssue& b) { return a.tick < b.tick; })->tick;
        if (tick < last_issue_tick + 60) settled = false;
        for (const auto& entry : tracks) {
            const auto& track = entry.second;
            const bool quiet = tick > track.last_move_tick + 120;
            if (!track.installed && !track.refused && !track.no_route && tick < issues[track.issue].tick + 900) { settled = false; continue; }
            const bool ended = track.end_order == LandMoveOrder::idle || track.end_order == LandMoveOrder::reached
                || track.end_order == LandMoveOrder::dropped;
            const bool stalled = tick > track.last_move_tick + 600; // following but not moving: stuck for 20 s
            if (!(quiet && ended) && !stalled && !(track.refused || track.no_route)) settled = false;
        }
        if (finish_on_settle && settled) { ++tick; break; }
    }
    MRun out;
    out.issues = issues;
    if (!finish_on_settle) out.nearest_own_member_to_goal = nearest_player_one_member(session, issues.front().goal);
    // Contacts at the end for squads that did not arrive.
    const auto describe_contacts = [&](const EntityId id) {
        std::string text;
        std::set<EntityId> pads;
        for (const auto& pad : movement->pads()) pads.insert(pad.object);
        for (const auto& contact : movement->contacts()) {
            if (contact.first != id && contact.second != id) continue;
            const auto other = contact.first == id ? contact.second : contact.first;
            std::string who = "terrain";
            if (other != 0) {
                who = "other";
                if (pads.count(other)) who = "pad";
                else if (const auto owner = owner_of(other)) who = *owner == 1 ? "own_squad" : "enemy_squad";
                else for (const auto& member : movement->members())
                    if (member.object == other) {
                        const auto& squads = movement->squads();
                        if (member.squad < squads.size()) {
                            if (const auto o = owner_of(squads[member.squad].object)) who = *o == 1 ? "own_squad" : "enemy_squad";
                        }
                    }
            }
            if (!text.empty()) text += "+";
            text += contact_kind_name(contact.kind) + "/" + contact_state_name(contact.state) + "/" + who;
        }
        return text.empty() ? std::string("none") : text;
    };
    for (const auto& [id, track] : tracks) {
        MOutcome outcome;
        outcome.issue = track.issue;
        outcome.squad = id;
        const auto& issue = issues[track.issue];
        std::uint32_t final_mask{};
        for (const auto& member : movement->members()) {
            const auto& squads = movement->squads();
            if (member.squad >= squads.size() || squads[member.squad].object != id) continue;
            if (outcome.type.empty()) {
                outcome.type = member.source.type;
                outcome.kind = std::string(units::to_string(member.source.kind));
                final_mask = member.mask;
            }
            outcome.nearest_member_to_goal = std::min(outcome.nearest_member_to_goal, planar(member.position, issue.goal));
        }
        const auto* final_grid = session.land_occupancy();
        if (final_grid) {
            const auto& terrain = final_grid->terrain();
            const auto x = land_cell_of(track.final_position.x, terrain.spacing(), terrain.width());
            const auto y = land_cell_of(track.final_position.y, terrain.spacing(), terrain.height());
            outcome.final_admitted = x && y && final_grid->admits(*x, *y, final_mask)
                && std::none_of(movement->pads().begin(), movement->pads().end(),
                    [&](const auto& pad) { return inside_pad(pad, track.final_position); });
        }
        outcome.moved = track.moved;
        outcome.path_length = track.path_length; outcome.path_nodes = track.path_nodes;
        outcome.last_motion = track.last_move_tick; outcome.blocked_ticks = track.blocked_ticks;
        outcome.start = track.start; outcome.end = track.final_position;
        outcome.stopped = track.end_order == LandMoveOrder::reached || track.end_order == LandMoveOrder::idle;
        outcome.tick_settled = tick;
        outcome.d_goal_final = planar(track.final_position, issue.goal);
        outcome.tolerance = std::max(track.extent, 40.0) + track.slot;
        outcome.contact = describe_contacts(id);
        if (track.installed) {
            outcome.latency = track.installed_tick - issue.tick;
            outcome.d_goal_placed = planar(track.placed, issue.goal);
            outcome.d_placed_final = planar(track.placed, track.final_position);
        }
        const bool near_goal = outcome.d_goal_final <= outcome.tolerance;
        const bool legal = issue.legal_point;
        const bool arrived_at_placed = track.installed && outcome.d_placed_final <= outcome.tolerance;
        const bool walking = track.end_order == LandMoveOrder::following && tick - track.last_move_tick < 120;
        if (near_goal) { outcome.klass = "ok"; outcome.cause = "ok"; }
        else if (track.refused) { outcome.klass = "fail"; outcome.cause = "refused_no_legal_destination/" + issue.goal_class; }
        else if (track.no_route) { outcome.klass = "fail"; outcome.cause = "search_found_no_route/" + issue.goal_class; }
        else if (!track.installed) { outcome.klass = "fail"; outcome.cause = "never_installed/" + issue.goal_class; }
        else if (arrived_at_placed) {
            // The squad reached the route's end; the click and the route's end differ.
            // A click on ground the squad cannot stand on ends at the nearest legal point: fine when close, a failure when far.
            const bool close = outcome.d_goal_placed <= 150.0;
            outcome.klass = !legal && close ? "ok_adjusted" : "fail";
            outcome.cause = std::string(legal ? "destination_moved_though_click_legal/" : close ? "destination_moved_near/" : "destination_moved_far/") + issue.goal_class;
        } else if (walking) { outcome.klass = "fail"; outcome.cause = "still_walking_at_cap/" + issue.goal_class; }
        else {
            outcome.klass = "fail";
            const auto stop = order_name(track.end_order);
            outcome.cause = "stopped_on_the_way/" + stop + "/" + (outcome.contact == "none" ? std::string("no_contact") : outcome.contact.substr(0, outcome.contact.find('+')));
            if (track.end_order == LandMoveOrder::following) outcome.cause = "stalled_following/" + (outcome.contact == "none" ? std::string("no_contact") : outcome.contact.substr(0, outcome.contact.find('+')));
        }
        out.outcomes.push_back(std::move(outcome));
    }
    return out;
}

struct MAggregate {
    std::size_t orders{}, squads{}, ok{}, adjusted{}, fail{}, legal_squads{}, legal_fail{};
    std::map<std::string, std::size_t> by_cause;
};

void tabulate(std::ostream& out, const std::string& title, const std::vector<MScenario>& scenarios, const std::vector<MRun>& results) {
    MAggregate all;
    std::map<std::string, MAggregate> by_category, by_selection;
    std::map<std::string, std::string> example;
    std::ostringstream rows;
    rows << "scenario,issue,category,selection,squad,type,kind,goal_class,legal,goal_x,goal_y,placed_d_goal,final_d_goal,final_d_placed,tol,moved,latency,class,cause,contact\n";
    for (std::size_t s = 0; s < results.size(); ++s) {
        const auto& result = results[s];
        std::set<std::size_t> all_issues;
        for (const auto& outcome : result.outcomes) {
            const auto& issue = result.issues[outcome.issue];
            for (auto* aggregate : {&all, &by_category[issue.category], &by_selection[issue.selection]}) {
                ++aggregate->squads;
                if (outcome.klass == "ok") ++aggregate->ok; else if (outcome.klass == "ok_adjusted") ++aggregate->adjusted; else { ++aggregate->fail; ++aggregate->by_cause[outcome.cause]; }
                if (issue.legal_point) { ++aggregate->legal_squads; if (outcome.klass == "fail") ++aggregate->legal_fail; }
            }
            if (outcome.klass == "fail" && !example.count(outcome.cause)) {
                std::ostringstream e;
                e << scenarios[s].name << " squad " << outcome.squad << " (" << outcome.type << ") goal " << std::fixed << std::setprecision(0)
                  << real(issue.goal.x) << "," << real(issue.goal.y) << " final " << outcome.d_goal_final << " away, " << outcome.tick_settled << " ticks";
                example[outcome.cause] = e.str();
            }
            all_issues.insert(outcome.issue);
            rows << scenarios[s].name << ',' << outcome.issue << ',' << issue.category << ',' << issue.selection << ',' << outcome.squad << ',' << outcome.type << ','
                 << outcome.kind << ',' << issue.goal_class << ',' << issue.legal_point << ',' << std::fixed << std::setprecision(1) << real(issue.goal.x) << ',' << real(issue.goal.y) << ','
                 << outcome.d_goal_placed << ',' << outcome.d_goal_final << ',' << outcome.d_placed_final << ',' << outcome.tolerance << ',' << outcome.moved << ','
                 << outcome.latency << ',' << outcome.klass << ',' << outcome.cause << ',' << outcome.contact << '\n';
        }
        all.orders += all_issues.size();
        for (const auto i : all_issues) { by_category[result.issues[i].category].orders += 1; by_selection[result.issues[i].selection].orders += 1; }
    }
    const auto pct = [](const std::size_t part, const std::size_t whole) {
        std::ostringstream text;
        text << std::fixed << std::setprecision(1) << (whole ? 100.0 * static_cast<double>(part) / static_cast<double>(whole) : 0.0) << '%';
        return text.str();
    };
    out << "## " << title << "\n\n";
    out << "Orders: " << all.orders << ", ordered squads: " << all.squads << ". ok (within tolerance of the click): " << all.ok << " (" << pct(all.ok, all.squads)
        << "), ok-adjusted (the click is not legal ground, squad ended at the nearest legal point): " << all.adjusted << " (" << pct(all.adjusted, all.squads)
        << "), FAIL: " << all.fail << " (" << pct(all.fail, all.squads) << "). Failures on clicks that were legal clear ground: " << all.legal_fail << " of " << all.legal_squads
        << " (" << pct(all.legal_fail, all.legal_squads) << ").\n\n";
    out << "| cause | squads | % of ordered | example |\n|---|---|---|---|\n";
    std::vector<std::pair<std::size_t, std::string>> ordered;
    for (const auto& [cause, count] : all.by_cause) ordered.push_back({count, cause});
    std::sort(ordered.rbegin(), ordered.rend());
    for (const auto& [count, cause] : ordered) out << "| " << cause << " | " << count << " | " << pct(count, all.squads) << " | " << example[cause] << " |\n";
    out << "\n| category | orders | squads | ok | adjusted | fail | fail % | legal-click fail % |\n|---|---|---|---|---|---|---|---|\n";
    for (const auto& [name, a] : by_category)
        out << "| " << name << " | " << a.orders << " | " << a.squads << " | " << a.ok << " | " << a.adjusted << " | " << a.fail << " | " << pct(a.fail, a.squads) << " | " << pct(a.legal_fail, a.legal_squads) << " |\n";
    out << "\n| selection | orders | squads | ok | adjusted | fail | fail % |\n|---|---|---|---|---|---|---|\n";
    for (const auto& [name, a] : by_selection)
        out << "| " << name << " | " << a.orders << " | " << a.squads << " | " << a.ok << " | " << a.adjusted << " | " << a.fail << " | " << pct(a.fail, a.squads) << " |\n";
    out << "\nPer-squad rows (csv):\n\n```\n" << rows.str() << "```\n\n";
}

void check_vehicle_orders(const Prepared& prepared, std::string_view type, const std::initializer_list<Vec2> goals,
    double maximum_click_distance = 20.0) {
    auto probe = take(TacticalSession::create(prepared.land.start.setup, prepared.land.content));
    const auto* movement = probe.land_movement();
    if (!movement) throw std::runtime_error("missing stock vehicle movement");
    EntityId id{};
    for (const auto& member : movement->members()) {
        const auto root = movement->squads()[member.squad].object;
        const auto unit = probe.unit_state(root);
        if (unit && unit->owner == 1 && core::iequals(member.source.type, type) && (!id || root < id)) id = root;
    }
    if (!id) throw std::runtime_error("missing stock vehicle " + std::string(type));
    const sim::InlineExecutor serial;
    for (const auto goal : goals) {
        MIssue order;
        order.ids = {id}; order.goal = goal; order.tick = 5;
        order.category = "vehicle_order"; order.selection = "single";
        const auto run = run_scenario(prepared, serial, MScenario{"vehicle_order", {order}}, 2400);
        if (run.outcomes.size() != 1) throw std::runtime_error("missing vehicle order outcome");
        const auto& row = run.outcomes.front();
        std::ostringstream result;
        result << prepared.fixture.map << " " << type << " at click (" << real(goal.x) << ", " << real(goal.y)
               << "), error " << row.d_goal_final << ", installed endpoint error " << row.d_placed_final;
        expect(row.stopped && row.d_goal_final <= maximum_click_distance && row.d_placed_final <= 1.0, result.str());
    }
}

bool matches_point(Vec2 actual, land_path_battery::Point recorded) {
    // Stock coordinates in the matched order log have six significant digits.
    return std::abs(real(actual.x) - recorded.x) <= 0.01 && std::abs(real(actual.y) - recorded.y) <= 0.01;
}

// One line per step of a single order, with the answer of the terrain test that uses the body radius (no authored grid width).
// Two builds that travel a different distance on the same route part at the first line that differs.
void print_walk(const Prepared& prepared, const EntityId id, const Vec2 goal, const std::uint64_t ticks,
    bool include_holds = false) {
    auto session = take(TacticalSession::create(prepared.land.start.setup, prepared.land.content));
    const auto* movement = session.land_movement();
    const sim::InlineExecutor serial;
    const auto body = [&]() -> const LandMovingMember& {
        for (const auto& member : movement->members()) if (movement->squads()[member.squad].object == id) return member;
        throw std::runtime_error("missing walk subject");
    };
    auto last = body().position;
    for (std::uint64_t tick = 0; tick < ticks; ++tick) {
        if (tick == 5) must(session.submit(PlayerCommand{{tick, 1, 1}, {id}, MovePayload{{goal.x, goal.y, {}}}}));
        static_cast<void>(take(session.step(serial)));
        const auto& member = body();
        if (!include_holds && member.position == last) continue;
        const auto& squad = movement->squads()[member.squad];
        std::string rows;
        for (const auto& row : movement->contacts()) if (row.first == id || row.second == id) {
            rows += ' ' + contact_kind_name(row.kind) + '/' + contact_state_name(row.state) + '/' + std::to_string(row.first) + '-'
                + std::to_string(row.second) + "/s" + std::to_string(row.first_stopped ? 1 : 0) + std::to_string(row.second_stopped ? 1 : 0);
            if (include_holds) rows += "/retry=" + std::to_string(row.retry_remaining) + "/failed=" + std::to_string(row.retry_failed)
                + "/charged=" + std::to_string(row.charged_nodes);
        }
        if (include_holds && !squad.path.nodes.empty()) {
            const auto end = squad.path.nodes.back();
            if (end != goal) {
                for (const auto& peer : movement->members()) {
                    const auto& other = movement->squads()[peer.squad];
                    if (other.object == id || planar(other.position, goal) > real(member.profile.radius) + real(peer.profile.radius)) continue;
                    rows += " peer=" + std::to_string(other.object) + "/gap=" + std::to_string(planar(other.position, end))
                        + "/reach=" + std::to_string(real(member.profile.radius) + real(peer.profile.radius));
                }
            }
            rows += " end=" + std::to_string(real(end.x)) + "/" + std::to_string(real(end.y));
            if (squad.temporary_first) rows += " next=" + std::to_string(squad.temporary_next);
        }
        const bool radius_admits = land_segment_admitted(*session.land_occupancy(), last, member.position, member.profile.radius, member.mask);
        std::cout << "WALK," << tick << ',' << std::setprecision(9) << real(member.position.x) << ',' << real(member.position.y) << ','
            << real(member.facing) << ',' << real(member.speed) << ',' << radius_admits << ',' << real(squad.position.x) << ','
            << real(squad.position.y) << ',' << real(squad.speed) << ',' << real(squad.assigned_speed) << ',' << squad.terrain_blocked << ','
            << order_name(squad.order) << ',' << squad.next_node << '/' << squad.path.nodes.size() << ',' << squad.temporary_path.nodes.size()
            << ',' << movement->contacts().size() << ',' << rows << std::setprecision(6) << '\n';
        last = member.position;
    }
}

void run_path_battery(Prepared& prepared, const land_path_battery::MapCases& field,
    const std::string_view company, const bool smoke) {
    const auto& matrix = land_path_battery::expected_orders;
    const auto row = std::find_if(matrix.begin(), matrix.end(), [&](const auto& entry) {
        return entry.map == field.name && entry.company == company;
    });
    if (row == matrix.end()) throw std::runtime_error("missing stock battery expectations");

    const auto& roster = prepared.land.start.units;
    const auto root_unit = std::find_if(roster.begin(), roster.end(), [&](const auto& unit) {
        return unit.state.owner == 1 && core::iequals(unit.type, company);
    });
    if (root_unit == roster.end()) throw std::runtime_error("missing stock company " + std::string(company));
    // Building clicks use the authored marker even on Endor. Stage only the
    // session copy at the common measured start so all six subjects are present.
    const Vec2 spawn{root_unit->state.position.x, root_unit->state.position.y};
    if (field.name == "endor") {
        auto& setup = prepared.land.start.setup.units;
        const auto staged = std::find_if(setup.begin(), setup.end(), [&](const auto& unit) {
            return unit.entity_id == root_unit->state.entity_id;
        });
        if (staged == setup.end()) throw std::runtime_error("missing Endor setup unit");
        staged->position.x = fixed_of(field.start.x);
        staged->position.y = fixed_of(field.start.y);
    }

    auto probe = take(TacticalSession::create(prepared.land.start.setup, prepared.land.content));
    const auto* movement = probe.land_movement();
    if (!movement) throw std::runtime_error("path battery requires land movement");
    EntityId id{};
    for (const auto& squad : movement->squads()) {
        const auto root = probe.unit_state(squad.object);
        if (root && root->owner == 1 && squad.maximum_speed > Fixed{} && (!id || squad.object < id)) id = squad.object;
    }
    if (!id) throw std::runtime_error("no mobile squad for " + std::string(company));
    const sim::InlineExecutor serial;
    const auto issue = [&](std::string_view category, Vec2 goal, land_path_battery::ExpectedEnd expected) {
        const auto& volumes = prepared.inputs.map.volumes;
        if (volumes.size() != 1) throw std::runtime_error("expected one stock land-map volume");
        const auto& bounds = volumes.front();
        if (real(goal.x) < bounds.minimum.x || real(goal.x) > bounds.maximum.x
            || real(goal.y) < bounds.minimum.y || real(goal.y) > bounds.maximum.y)
            throw std::runtime_error("ordinary path battery click outside the authored map volume");
        MIssue order;
        order.ids = {id}; order.goal = goal; order.category = category; order.selection = "single";
        order.tick = 5;
        // An AT-AT spends about 150 ticks on its first turn. Let the longest Naboo detour end before the cap.
        const auto run = run_scenario(prepared, serial, MScenario{"battery", {order}}, 3000);
        if (run.outcomes.size() != 1) throw std::runtime_error("no path battery outcome");
        const auto& r = run.outcomes.front();
        std::cout << "BATTERY," << field.name << ',' << company << ',' << r.type << ',' << category
            << ',' << real(goal.x) << ',' << real(goal.y) << ',' << real(r.start.x) << ',' << real(r.start.y)
            << ',' << real(r.end.x) << ',' << real(r.end.y) << ',' << r.d_goal_final << ',' << r.path_length
            << ',' << r.path_nodes << ',' << r.moved << ',' << r.last_motion << ',' << r.tick_settled
            << ',' << r.blocked_ticks << ',' << r.stopped << ',' << run.issues.front().goal_class << ',' << r.cause << std::endl;
        const bool no_route = expected.cause.starts_with("search_found_no_route/");
        const bool walking = expected.cause.starts_with("still_walking_at_cap/");
        const bool route_matches = no_route ? r.path_nodes == 0 && !r.stopped
                                           : r.path_nodes > 0 && r.stopped == !walking;
        std::ostringstream message;
        message << field.name << ' ' << company << ' ' << category << " at (" << real(goal.x) << ", " << real(goal.y)
                << ") expected " << row->member << " from (" << field.start.x << ", " << field.start.y << "), "
                << expected.cause << " within " << expected.max_distance << ", got " << r.type << " from ("
                << real(r.start.x) << ", " << real(r.start.y) << "), " << r.cause << " at " << r.d_goal_final
                << ", nodes " << r.path_nodes << ", stopped " << r.stopped;
        expect(core::iequals(r.type, row->member) && matches_point(r.start, field.start)
            && route_matches && r.cause == expected.cause && r.d_goal_final <= expected.max_distance, message.str());
        // A short move can end on a parked vehicle after more than one detour.
        // Include the remaining route end so a cut can be distinguished from a hold.
        if (field.name == "naboo" && company == "Imperial_Armor_Group"
            && (matches_point(goal, {1500, 3600}) || (category == "long" && r.cause != expected.cause)))
            print_walk(prepared, id, goal, r.tick_settled, true);
        if (field.name == "naboo" && company == "Imperial_Heavy_Assault_Company" && matches_point(goal, {1440, 3640})) {
            // #12441: 182.3986 before walkers kept their positions on the coarse grid measured in the
            // original's braking (#11841). The settle tick did not move.
            std::ostringstream walk;
            walk << "Naboo AT-AT (1440, 3640) expected settle tick 604 and travel 182.4045, got "
                 << r.tick_settled << " and " << std::setprecision(9) << r.moved;
            expect(r.tick_settled == 604 && std::abs(r.moved - 182.4045) <= 0.0005, walk.str());
        }
        // The scout can still reach this click after several unnecessary stop-turns.
        // Check the walk itself against the six-significant-digit stock order log.
        if (field.name == "naboo" && company == "Imperial_Heavy_Scout_Squad" && matches_point(goal, {1440, 3640})) {
            std::ostringstream walk;
            // The walker pushes an idle squad aside on its way. That push stalls at tick 82, when the walker is already past:
            // it keeps its speed (WLPA-97). Before, both were stopped for one tick, which made the travel 195.744.
            walk << "Naboo scout (1440, 3640) expected settle tick 251 and travel 195.834, got "
                 << r.tick_settled << " and " << std::setprecision(9) << r.moved;
            expect(r.tick_settled == 251 && std::abs(r.moved - 195.834) <= 0.0005, walk.str());
            print_walk(prepared, id, goal, r.tick_settled);
        }
    };
    if (smoke) {
        const bool soldiers = company == land_path_battery::companies.front();
        issue("owner", soldiers ? Vec2{fixed_of(1285.4515565), fixed_of(3494.47993958)}
                                : Vec2{fixed_of(1437.5194338), fixed_of(3477.11376953)}, land_path_battery::cell);
        return;
    }
    std::size_t next_order = 0;
    for (const auto& point : field.clicks)
        issue(point.kind, {fixed_of(point.x), fixed_of(point.y)}, row->ends.at(next_order++));
    std::vector<Vec2> buildings;
    for (const auto& unit : prepared.land.start.units)
        if (unit.role == skirmish::UnitRole::station && unit.state.owner == 1)
            buildings.push_back({unit.state.position.x, unit.state.position.y});
    std::stable_sort(buildings.begin(), buildings.end(), [&](Vec2 a, Vec2 b) { return planar(spawn, a) < planar(spawn, b); });
    std::size_t tested = 0;
    for (const auto centre : buildings) {
        const auto distance = planar(spawn, centre);
        if (distance < 1.0) continue;
        const Vec2 goal{fixed_of(real(centre.x) + 100.0 * (real(centre.x) - real(spawn.x)) / distance),
            fixed_of(real(centre.y) + 100.0 * (real(centre.y) - real(spawn.y)) / distance)};
        const auto recorded = field.past_buildings.at(tested);
        std::ostringstream message;
        message << field.name << ' ' << company << " building " << tested << " expected (" << recorded.x
                << ", " << recorded.y << "), got (" << real(goal.x) << ", " << real(goal.y) << ')';
        expect(matches_point(goal, recorded), message.str());
        issue("past_building", goal, row->ends.at(next_order++));
        if (++tested == field.past_buildings.size()) break;
    }
    expect(tested == field.past_buildings.size() && next_order == row->ends.size(), "path battery exercised both building orders");
}

void run_capture_point_order(const Prepared& prepared) {
    auto session = take(TacticalSession::create(prepared.land.start.setup, prepared.land.content));
    const auto* movement = session.land_movement();
    if (!movement) throw std::runtime_error("capture fixture has no land movement");
    MIssue order;
    order.tick = 11;
    order.ids = {1670};
    order.goal = {fixed_of(985.809998), fixed_of(1904.5)};
    double nearest_start = std::numeric_limits<double>::infinity();
    std::size_t members = 0;
    for (const auto& member : movement->members()) {
        if (movement->squads()[member.squad].object != order.ids.front()) continue;
        ++members;
        nearest_start = std::min(nearest_start, planar(member.position, order.goal));
    }
    const auto nearest_own_start = nearest_player_one_member(session, order.goal);
    expect(members == 9 && std::abs(nearest_start - 1609.44) < 0.1,
        "capture fixture matches the nine-member squad and its starting distance");
    const sim::InlineExecutor serial;
    const auto run = run_scenario(prepared, serial, MScenario{"reinforcement_point", {order}}, 4200, false);
    if (run.outcomes.size() != 1) throw std::runtime_error("missing Naboo capture outcome");
    const auto& row = run.outcomes.front();
    expect(row.path_nodes > 0 && row.stopped && row.d_goal_final <= 20.0,
        "the ordered stormtrooper squad settles within one cell of the reinforcement point");
    std::cout << "CAPTURE_POINT subject=" << row.squad << " type=" << row.type << " tick=" << order.tick
        << " nodes=" << row.path_nodes << " route=" << row.path_length << " travel=" << row.moved
        << " last_motion=" << row.last_motion << " blocked=" << row.blocked_ticks
        << " root_error=" << row.d_goal_final << " click_to_route_end=" << row.d_goal_placed
        << " nearest_start=" << nearest_start << " nearest_final=" << row.nearest_member_to_goal
        << " nearest_own_start=" << nearest_own_start << " nearest_own_final=" << run.nearest_own_member_to_goal
        << " observed_ticks=" << row.tick_settled << " click_class=" << run.issues.front().goal_class
        << " cause=" << row.cause << '\n';
}

// #12303: the original's AI takes the neutral small shield slot on Naboo. A squad standing beside it takes it here too.
void run_shield_slot_capture(Prepared& prepared) {
    constexpr std::string_view slot_type = "N_Small_Ground_Base_Shield_Build_Pad";
    const auto& units = prepared.land.start.units;
    const auto slot = std::find_if(units.begin(), units.end(), [&](const auto& unit) { return core::iequals(unit.type, slot_type); });
    const auto squad = std::find_if(units.begin(), units.end(), [](const auto& unit) {
        return unit.state.owner == 1 && core::iequals(unit.type, "Imperial_Stormtrooper_Squad"); });
    if (slot == units.end() || squad == units.end()) throw std::runtime_error("Naboo has no small shield slot or no stormtrooper squad");
    const auto* profile = prepared.land.content.economy.pads.point(skirmish::type_id(std::string(slot_type)));
    expect(profile != nullptr && profile->build_pad && profile->captures && real(profile->radius) == 250.0
            && real(profile->transition_seconds) == 5.0,
        "the small shield slot captures with its authored radius 250 and time 5");
    auto& setup = prepared.land.start.setup.units;
    const auto staged = std::find_if(setup.begin(), setup.end(), [&](const auto& row) { return row.entity_id == squad->state.entity_id; });
    if (staged == setup.end()) throw std::runtime_error("missing squad setup unit");
    staged->position.x = fixed_of(real(slot->state.position.x) + 120.0);
    staged->position.y = slot->state.position.y;
    const auto id = slot->state.entity_id;
    auto session = take(TacticalSession::create(prepared.land.start.setup, prepared.land.content));
    const auto before = session.unit_state(id);
    expect(before && before->owner == prepared.land.content.economy.pads.neutral, "the small shield slot starts neutral");
    const sim::InlineExecutor serial;
    int tick = 0;
    for (; tick < 600; ++tick) {
        take(session.step(serial));
        if (const auto now = session.unit_state(id); now && now->owner == 1) break;
    }
    const auto after = session.unit_state(id);
    expect(after && after->owner == 1, "the squad beside the small shield slot takes it");
    expect(tick >= 100, "the slot is not taken before its transition time has run");
    std::cout << "SHIELD_SLOT entity=" << id << " owner=" << (after ? after->owner : 0) << " tick=" << tick + 1 << '\n';
}

// Group orders for side-by-side comparison with the original (each company root is staged at a fixed offset from
// the map's battery start; one move names every mobile squad). GROUP rows sample every member each 15 ticks.
struct GroupCompany { std::string_view type; double dx, dy; };
struct GroupCase { std::string_view map, name; std::vector<GroupCompany> companies; land_path_battery::Point click; };
const std::vector<GroupCompany>& group_mixed() {
    static const std::vector<GroupCompany> mixed{{"Imperial_Stormtrooper_Squad", 0, 0}, {"Imperial_Stormtrooper_Squad", 0, 80},
        {"Imperial_Heavy_Scout_Squad", -90, 0}, {"Imperial_Armor_Group", -90, 90}, {"Imperial_Light_Scout_Squad", 90, 0}};
    return mixed;
}
const std::vector<GroupCompany>& group_infantry() {
    static const std::vector<GroupCompany> infantry{{"Imperial_Stormtrooper_Squad", 0, 0}, {"Imperial_Stormtrooper_Squad", 0, 70},
        {"Imperial_Stormtrooper_Squad", 70, 0}, {"Imperial_Stormtrooper_Squad", 70, 70}};
    return infantry;
}
const std::vector<GroupCase>& group_cases() {
    static const std::vector<GroupCase> cases{
        {"naboo", "naboo_infantry_long", group_infantry(), {2060, 3700}},
        {"naboo", "naboo_mixed_long", group_mixed(), {2060, 3700}},
        {"naboo", "naboo_mixed_choke", group_mixed(), {1080, 3440}},
        {"naboo", "naboo_mixed_detour", group_mixed(), {920, 2660}},
        {"tatooine", "tatooine_mixed_long", group_mixed(), {1520, 1080}},
        {"tatooine", "tatooine_mixed_choke", group_mixed(), {1140, 1660}},
        {"endor", "endor_mixed_long", group_mixed(), {720, 3640}},
        {"endor", "endor_mixed_choke", group_mixed(), {960, 3560}},
        // Matched with the original (19 Dec, GTX rig, debug build): the Empire's four stormtrooper squads stood at these
        // centres (absolute, offsets from the battery start) when one group order sent them to (2060, 3700).
        {"naboo", "naboo_retail4_long", {{"Imperial_Stormtrooper_Squad", 985 - 1369.92, 1905 - 3477.11},
            {"Imperial_Stormtrooper_Squad", 2420 - 1369.92, 2041 - 3477.11}, {"Imperial_Stormtrooper_Squad", 3588 - 1369.92, 1584 - 3477.11},
            {"Imperial_Stormtrooper_Squad", 1045 - 1369.92, 1767 - 3477.11}}, {2060, 3700}},
        // Matched with the original: the three vehicle companies spawned at the same points (company types) and ordered together.
        {"naboo", "naboo_vehicles_long", {{"Imperial_Heavy_Scout_Squad", -90, 0}, {"Imperial_Armor_Group", -90, 90},
            {"Imperial_Light_Scout_Squad", 90, 0}}, {2060, 3700}},
        // The same without the scouts: four AT-STs and four M1s, the vehicles of the second captured mixed run. There the group
        // stood around the click (centre 10 from it, units on both sides).
        {"naboo", "naboo_vehicles_retail8", {{"Imperial_Heavy_Scout_Squad", -90, 0}, {"Imperial_Armor_Group", -90, 90}}, {2060, 3700}},
        // The stock starting army of both sides, every Empire mobile squad in one order (select all, click).
        {"naboo", "naboo_army_long", {}, {2060, 3700}},
        {"naboo", "naboo_army_choke", {}, {1080, 3440}},
        {"tatooine", "tatooine_army_long", {}, {1520, 1080}},
        {"endor", "endor_army_long", {}, {720, 3640}},
    };
    return cases;
}

// Limits on the totals of a group order. One changed walker step makes the vehicles of a crowd meet at other moments, and then
// single squads end better or worse with no fault of their own (#12552 moved 31 of them). So the totals are held close, and a
// single squad only has the wide caps below. Every squad is still printed (GSQUAD, GSTALL). In the two mixed choke orders the
// crowd before the neck leaves one squad outside the click cap (Endor 271 from the click, Naboo 253); no other order may have one.
// Measured on 27 December plus at most 5 %. They are ceilings, not targets, and no evidence of the original's timing.
struct GroupLimits {
    std::string_view group;
    double mean_click, mean_gap; // to the click and to the squad's own route end
    std::size_t far_short;       // squads more than 50 from their route end
    std::uint64_t still_ticks;   // the longest stand of each squad, summed
    std::size_t over_cap{0};     // squads beyond squad_click_cap
};
constexpr GroupLimits group_limits[] = {
    {"endor_army_long", 66.6, 0.0, 0, 79},
    {"endor_mixed_choke", 196.1, 46.9, 6, 862, 1},
    {"endor_mixed_long", 116.8, 7.0, 0, 555},
    {"naboo_army_choke", 44.6, 0.0, 0, 38},
    {"naboo_army_long", 61.5, 0.0, 0, 109},
    {"naboo_infantry_long", 66.3, 2.8, 0, 181},
    {"naboo_mixed_choke", 169.4, 37.3, 4, 2084, 1},
    {"naboo_mixed_detour", 127.7, 21.7, 3, 1190},
    {"naboo_mixed_long", 75.7, 40.0, 4, 1072},
    {"naboo_retail4_long", 88.0, 0.0, 0, 88},
    {"naboo_vehicles_long", 118.2, 2.5, 0, 620},
    {"naboo_vehicles_retail8", 98.4, 4.6, 0, 520},
    {"tatooine_army_long", 74.5, 0.0, 0, 52},
    {"tatooine_mixed_choke", 144.9, 22.3, 2, 496},
    {"tatooine_mixed_long", 123.4, 17.8, 2, 1040},
};
constexpr double squad_click_cap = 250.0;
constexpr std::uint64_t squad_still_cap = 600; // 20 seconds; the longest in four original mixed orders was 10.833

void run_group_trace(Prepared& prepared, const GroupCase& group, const land_path_battery::MapCases& field, const std::uint64_t cap) {
    // Stage each listed company root, in roster order, at its offset from the common start.
    std::vector<bool> used(group.companies.size());
    auto& setup = prepared.land.start.setup.units;
    for (const auto& unit : prepared.land.start.units) {
        if (unit.state.owner != 1) continue;
        for (std::size_t i = 0; i < group.companies.size(); ++i) {
            if (used[i] || !core::iequals(unit.type, group.companies[i].type)) continue;
            const auto staged = std::find_if(setup.begin(), setup.end(), [&](const auto& row) { return row.entity_id == unit.state.entity_id; });
            if (staged == setup.end()) throw std::runtime_error("missing group setup unit");
            staged->position.x = fixed_of(field.start.x + group.companies[i].dx);
            staged->position.y = fixed_of(field.start.y + group.companies[i].dy);
            used[i] = true;
            break;
        }
    }
    if (std::find(used.begin(), used.end(), false) != used.end()) throw std::runtime_error("group company missing from the roster");
    auto session = take(TacticalSession::create(prepared.land.start.setup, prepared.land.content));
    const auto* movement = session.land_movement();
    if (!movement) throw std::runtime_error("group trace requires land movement");
    std::vector<EntityId> ids;
    for (const auto& squad : movement->squads()) {
        const auto root = session.unit_state(squad.object);
        if (root && root->owner == 1 && squad.maximum_speed > Fixed{}) ids.push_back(squad.object);
    }
    std::sort(ids.begin(), ids.end());
    if (ids.empty()) throw std::runtime_error("no mobile group squads");
    const Vec2 click{fixed_of(group.click.x), fixed_of(group.click.y)};
    const sim::InlineExecutor serial;
    std::map<EntityId, Vec2> last;
    std::map<EntityId, std::uint64_t> last_motion;
    std::map<EntityId, std::uint64_t> still, longest_still, stall_end;
    bool walker_took_south_route = false;
    std::map<EntityId, double> moved;
    std::map<EntityId, Vec2> first;
    // Distance from a squad to the end of its own route on the tick its order became reached: an arrival is there, an
    // order the contact ladder ended in place (WLPA-97) is not.
    std::map<EntityId, double> reached_gap;
    // Length of the route each squad was first given for the order (its position, then every node): a long way round a
    // choke is the route, not a loop.
    std::map<EntityId, double> route_length;
    std::map<EntityId, std::uint64_t> route_tick; // when a squad got its first route
    std::set<EntityId> planned;
    std::uint64_t overlap_samples = 0, worst_overlaps = 0, settled_tick = 0;
    std::uint64_t sequence = 1;
    const auto squad_index = [&](const EntityId id) -> std::optional<std::size_t> {
        const auto all = movement->squads();
        for (std::size_t i = 0; i < all.size(); ++i) if (all[i].object == id) return i;
        return std::nullopt;
    };
    const auto print_members = [&](const std::uint64_t tick) {
        const auto all = movement->squads();
        for (const auto& member : movement->members()) {
            if (member.squad >= all.size() || !std::binary_search(ids.begin(), ids.end(), all[member.squad].object)) continue;
            const auto& squad = all[member.squad];
            std::cout << "GROUP," << group.name << ',' << tick << ',' << squad.object << ',' << member.object << ',' << member.source.type
                << ',' << std::fixed << std::setprecision(2) << real(member.position.x) << ',' << real(member.position.y) << ','
                << std::setprecision(4) << real(member.facing) << ',' << std::setprecision(2) << real(member.speed) << ','
                << order_name(squad.order) << ',' << (member.terrain_blocked ? 1 : 0) << ',' << member.collision_lock << '\n';
            std::cout.unsetf(std::ios::floatfield);
        }
    };
    for (std::uint64_t tick = 0; tick < cap; ++tick) {
        if (tick == 5) {
            PlayerCommand command{{tick, 1, sequence++}, ids, MovePayload{{click.x, click.y, {}}}};
            must(session.submit(command));
        }
        static_cast<void>(take(session.step(serial)));
        const auto all = movement->squads();
        bool any_active = tick < 60;
        for (const auto id : ids) {
            const auto index = squad_index(id);
            if (!index) continue;
            const auto& squad = all[*index];
            if (group.name == "naboo_mixed_choke" && id == 1756 && real(squad.position.y) < 3000)
                walker_took_south_route = true;
            if (!first.count(id)) first[id] = squad.position;
            // Where the plan sends the squad, once, before contacts can shorten its route.
            if (tick > 5 && squad.formation != 0 && !squad.path.nodes.empty() && planned.insert(id).second) {
                const auto& end = squad.path.nodes.back();
                std::cout << "GPLAN," << group.name << ',' << tick << ',' << id << ',' << squad.formation << std::fixed << std::setprecision(2)
                    << ',' << real(end.x) << ',' << real(end.y) << ',' << real(squad.formation_slot.x) << ',' << real(squad.formation_slot.y)
                    << ',' << planar(end, click) << '\n';
                std::cout.unsetf(std::ios::floatfield);
            }
            const auto previous = last.count(id) ? last[id] : squad.position;
            const auto step = planar(previous, squad.position);
            const bool walking = squad.order == LandMoveOrder::following || squad.order == LandMoveOrder::recovering
                || squad.order == LandMoveOrder::yielded;
            if (tick >= 5 && walking && step <= 0.01) {
                if (++still[id] > longest_still[id]) {
                    longest_still[id] = still[id];
                    stall_end[id] = tick;
                }
            } else still[id] = 0;
            if (step > 0.01) { last_motion[id] = tick; moved[id] += step; }
            // Each original 1670 crossed 230 units of displacement by 20 s.
            // Count displacement so a loop around the start cannot pass.
            if (tick == 605 && group.name == "naboo_mixed_choke" && id == 1670)
                expect(planar(first[id], squad.position) >= 230.0, "Naboo 1670 must walk out of the opening hold within 20 seconds");
            // Original tanks displaced 480 and 561 units by 20 s. Even
            // allowing for a detour, neither should queue near the start.
            if (tick == 605 && group.name == "tatooine_mixed_long" && (id == 1265 || id == 1351))
                expect(planar(first[id], squad.position) >= 230.0, "Tatooine tanks must leave the opening queue within 20 seconds");
            if (tick > 5 && !route_length.count(id) && !squad.path.nodes.empty()) {
                double length = planar(squad.position, squad.path.nodes[std::min(squad.next_node, squad.path.nodes.size() - 1)]);
                for (auto k = squad.next_node + 1; k < squad.path.nodes.size(); ++k)
                    length += planar(squad.path.nodes[k - 1], squad.path.nodes[k]);
                route_length[id] = length;
                route_tick[id] = tick;
            }
            // Before it has its route a squad can still count as reached from an earlier state.
            if (route_tick.count(id) && !reached_gap.count(id)) {
                // Contacts run after movement. An idle container can be
                // pushed on its arrival tick before we see "reached".
                // The push has not moved it yet, so sample the gap now.
                const bool pushed = !squad.path.nodes.empty() && squad.order == LandMoveOrder::recovering && squad.temporary_first
                    && squad.next_node == squad.path.nodes.size()
                    && std::any_of(movement->contacts().begin(), movement->contacts().end(), [&](const auto& c) {
                        return c.state == LandContactState::infantry_push && c.installed && c.route_actor == id;
                    });
                if (squad.order == LandMoveOrder::reached || pushed)
                    reached_gap[id] = squad.path.nodes.empty() ? std::numeric_limits<double>::infinity() : planar(squad.position, squad.path.nodes.back());
            }
            last[id] = squad.position;
            if (squad.order == LandMoveOrder::following || squad.order == LandMoveOrder::recovering || tick < last_motion[id] + 90) any_active = true;
            // A squad that waits for its route stands still. The run must not end before it walks.
            if (squad.order == LandMoveOrder::dropped && tick < 600) any_active = true;
        }
        // Physical overlap between members of the order (body radii), sampled every 15 ticks.
        if (tick % 15 == 0) {
            std::uint64_t overlaps = 0;
            const auto members = movement->members();
            for (std::size_t a = 0; a < members.size(); ++a) {
                if (members[a].squad >= all.size() || !std::binary_search(ids.begin(), ids.end(), all[members[a].squad].object)) continue;
                for (std::size_t b = a + 1; b < members.size(); ++b) {
                    if (members[b].squad >= all.size() || !std::binary_search(ids.begin(), ids.end(), all[members[b].squad].object)) continue;
                    const auto reach = real(members[a].profile.radius) + real(members[b].profile.radius);
                    if (planar(members[a].position, members[b].position) + 0.5 < reach * 0.75) ++overlaps;
                }
            }
            if (overlaps) ++overlap_samples;
            worst_overlaps = std::max(worst_overlaps, overlaps);
            if (tick % 15 == 0) print_members(tick);
            // Squad state: formation, speeds, yield, route progress and the contact rows of its members.
            for (std::size_t i = 0; i < all.size(); ++i) {
                const auto& squad = all[i];
                if (!std::binary_search(ids.begin(), ids.end(), squad.object)) continue;
                std::string contacts;
                for (const auto& contact : movement->contacts()) {
                    bool mine = contact.first == squad.object || contact.second == squad.object;
                    for (const auto& member : movement->members())
                        if (member.squad == i && (member.object == contact.first || member.object == contact.second)) mine = true;
                    if (!mine) continue;
                    if (!contacts.empty()) contacts += '+';
                    contacts += contact_kind_name(contact.kind) + "/" + contact_state_name(contact.state) + "/" + std::to_string(contact.first)
                        + "-" + std::to_string(contact.second) + "/p" + std::to_string(contact.primary) + "/d"
                        + std::to_string(static_cast<int>(contact.deadlock_remaining)) + "/f" + std::to_string(contact.retry_failed ? 1 : 0)
                        + "/s" + std::to_string(contact.first_stopped ? 1 : 0) + std::to_string(contact.second_stopped ? 1 : 0);
                }
                std::cout << "GSTATE," << group.name << ',' << tick << ',' << squad.object << ',' << squad.formation << ','
                          << order_name(squad.order) << ',' << real(squad.speed) << ',' << real(squad.assigned_speed) << ','
                          << real(squad.collision_speed) << ',' << squad.yielding_to << ',' << squad.next_node << '/' << squad.path.nodes.size()
                          << ',' << squad.temporary_next << '/' << squad.temporary_path.nodes.size() << ',' << static_cast<int>(squad.straggler_wait_remaining)
                          << ',' << squad.turning << ',' << squad.awaiting_splice << ',' << (contacts.empty() ? "none" : contacts) << '\n';
            }
        }
        if (!any_active) { settled_tick = tick; break; }
    }
    if (!settled_tick) settled_tick = cap;
    print_members(settled_tick);
    const auto all = movement->squads();
    double worst = 0, mean = 0, gaps = 0;
    std::size_t count = 0, stuck = 0, far_short = 0, over_cap = 0;
    std::uint64_t stands = 0;
    std::string unfinished;
    for (const auto id : ids) {
        const auto index = squad_index(id);
        expect(index.has_value(), std::string(group.name) + " missing squad " + std::to_string(id));
        if (!index) continue;
        const auto& squad = all[*index];
        std::string type;
        Fixed body_speed;
        for (const auto& member : movement->members()) if (member.squad == *index) {
            type = member.source.type;
            // A lone vehicle must stand too: its body can circle a squad that has arrived. Walkers have their own stop.
            if (!squad.has_formation && !squad.generic_team && member.walker.pivot_rate == Fixed{}) body_speed = member.speed;
            break;
        }
        const auto distance = planar(squad.position, click);
        worst = std::max(worst, distance); mean += distance; ++count;
        const bool following = squad.order == LandMoveOrder::following || squad.order == LandMoveOrder::recovering;
        if (following && settled_tick >= last_motion[id] + 300) ++stuck;
        if (following || body_speed > Fixed{}) unfinished += ' ' + type + ' ' + std::to_string(id);
        const auto final_gap = squad.path.nodes.empty() ? std::numeric_limits<double>::infinity()
            : planar(squad.position, squad.path.nodes.back());
        const auto first_gap = reached_gap.count(id) ? reached_gap[id] : std::numeric_limits<double>::infinity();
        std::cout << std::setprecision(8);
        std::cout << "GSQUAD," << group.name << ',' << id << ',' << type << ',' << real(first[id].x) << ',' << real(first[id].y)
            << ',' << real(squad.position.x) << ',' << real(squad.position.y) << ',' << distance << ',' << moved[id] << ','
            << last_motion[id] << ',' << order_name(squad.order) << ',' << real(squad.formation_slot.x) << ',' << real(squad.formation_slot.y)
            << ',' << (squad.path.nodes.empty() ? 0.0 : planar(squad.path.nodes.back(), click))
            << ',' << (route_length.count(id) ? route_length[id] : 0.0) << ',' << first_gap << ',' << final_gap << '\n';
        gaps += final_gap; stands += longest_still[id];
        if (final_gap > 50.0) ++far_short;
        const bool walker = group.name == "naboo_mixed_choke" && id == 1756;
        const auto straight = planar(first[id], click);
        std::string problems;
        std::cout << "GSTALL," << group.name << ',' << id << ',' << longest_still[id] << ',' << stall_end[id] << '\n';
        if (distance > squad_click_cap) {
            ++over_cap; // limited per order below
            std::cout << "GCAP," << group.name << ',' << id << ',' << type << ',' << distance << '\n';
        }
        if (longest_still[id] > squad_still_cap) problems += " stationary=" + std::to_string(longest_still[id]);
        // The original and the comparison build both go south of y=3000.
        // A stalled push once completed the walk at node 6 of 76.
        if (walker && !walker_took_south_route) problems += " missed_south_route";
        // On main the last squad of these orders gets its route between the samples at ticks 60 and 75; the click is at tick 5.
        if (!route_tick.count(id) || route_tick[id] > 75)
            problems += " route_tick=" + (route_tick.count(id) ? std::to_string(route_tick[id]) : std::string("none"));
        if (squad.order != LandMoveOrder::reached)
            problems += std::string(" unfinished=") + order_name(squad.order);
        const auto route = route_length.count(id) ? route_length[id] : straight;
        if (moved[id] > 3.0 * straight + 1000.0 && moved[id] > 1.5 * route + 500.0)
            problems += " loop=" + std::to_string(moved[id]) + "/route=" + std::to_string(route);
        if (!problems.empty()) {
            std::cout << "GCHECK," << group.name << ',' << id << ',' << type << ',' << problems << '\n';
            expect(false, std::string(group.name) + " squad " + std::to_string(id) + " " + type + ":" + problems);
        }
    }
    std::cout << "GSUMMARY," << group.name << ",squads=" << count << ",settled_tick=" << settled_tick << ",mean_to_click="
              << (count ? mean / static_cast<double>(count) : 0.0) << ",worst_to_click=" << worst << ",stuck=" << stuck
              << ",overlap_samples=" << overlap_samples << ",worst_overlaps=" << worst_overlaps << std::endl;
    if (!unfinished.empty()) std::cout << "GUNFINISHED," << group.name << ',' << settled_tick << ',' << unfinished << '\n';
    const auto mean_click = count ? mean / static_cast<double>(count) : 0.0, mean_gap = count ? gaps / static_cast<double>(count) : 0.0;
    std::cout << "GTOTAL," << group.name << ',' << count << ',' << mean_click << ',' << mean_gap << ',' << far_short << ',' << stands << '\n';
    const auto limits = std::find_if(std::begin(group_limits), std::end(group_limits), [&](const auto& row) { return row.group == group.name; });
    if (limits != std::end(group_limits)) {
        std::ostringstream totals;
        totals << group.name << " totals: mean to click " << mean_click << " (limit " << limits->mean_click << "), mean gap " << mean_gap
               << " (" << limits->mean_gap << "), over 50 short " << far_short << " (" << limits->far_short << "), summed stands "
               << stands << " (" << limits->still_ticks << "), over " << squad_click_cap << " from the click " << over_cap
               << " (" << limits->over_cap << ')';
        constexpr double rounding = 1e-6; // of the printed distances
        expect(mean_click <= limits->mean_click + rounding && mean_gap <= limits->mean_gap + rounding && far_short <= limits->far_short
            && stands <= limits->still_ticks && over_cap <= limits->over_cap, totals.str());
    } else expect(false, std::string(group.name) + ": no limits for this group order");
    expect(unfinished.empty(), std::string(group.name) + ": every squad finishes the group order, unfinished at tick "
        + std::to_string(settled_tick) + ':' + unfinished);
}

// #12317: two stormtrooper squads dropped among three idle SPMA-Ts get no order. The one between two walkers used to be pushed
// off the one into the other, and its soldiers walked about until the push ran out of searches. Three placements of the squads
// beside the walkers are reported; the first is the one that showed it.
void check_idle_infantry_between_walkers(Prepared& prepared, const land_path_battery::MapCases& field, const double east,
    const double north, const bool bounded) {
    for (const auto& unit : prepared.land.start.units) {
        if (unit.state.owner != 1) continue;
        const bool infantry = core::iequals(unit.type, "Imperial_Stormtrooper_Squad");
        if (!infantry && !core::iequals(unit.type, "Imperial_Artillery_Corp")) continue;
        for (auto& row : prepared.land.start.setup.units) if (row.entity_id == unit.state.entity_id) {
            row.position.x = fixed_of(field.start.x + (infantry ? east : 0));
            row.position.y = fixed_of(field.start.y + (infantry ? north : 0));
        }
    }
    auto session = take(TacticalSession::create(prepared.land.start.setup, prepared.land.content));
    const auto* movement = session.land_movement();
    if (!movement) throw std::runtime_error("missing idle infantry movement");
    const sim::InlineExecutor serial;
    std::map<EntityId, Vec2> last;
    std::map<EntityId, double> walked;
    std::uint64_t last_motion = 0;
    std::size_t soldiers = 0, walkers = 0;
    double longest = 0, walker_travel = 0;
    for (std::uint64_t tick = 0; tick < 700; ++tick) {
        for (const auto& member : movement->members()) {
            const auto step = planar(last.try_emplace(member.object, member.position).first->second, member.position);
            last[member.object] = member.position;
            walked[member.object] += step;
            if (step > 0.0 && core::iequals(member.source.type, "Squad_Stormtrooper")) last_motion = tick;
        }
        static_cast<void>(take(session.step(serial)));
    }
    for (const auto& member : movement->members()) {
        if (core::iequals(member.source.type, "Squad_Stormtrooper")) { ++soldiers; longest = std::max(longest, walked[member.object]); }
        if (core::iequals(member.source.type, "SPMAT_Walker")) { ++walkers; walker_travel = std::max(walker_travel, walked[member.object]); }
    }
    std::ostringstream result;
    result << "idle infantry between idle SPMA-Ts (" << east << ' ' << north << "): longest soldier walk " << longest
           << ", last motion at tick " << last_motion << ", walker travel " << walker_travel;
    std::cout << result.str() << '\n';
    expect(soldiers == 18 && walkers == 3, "the idle scene has two stormtrooper squads and three SPMA-Ts");
    if (bounded) expect(longest < 200.0 && last_motion < 300 && walker_travel == 0.0, result.str());
}

// Three independently selectable heavy tanks on Alderaan. The clip gives radar positions, not
// command data. Use the cursor stops and the initial triangle as estimates, with one uninterrupted
// order and a wider start as controls. Measure the physical tanks separately from their route cursors.
void measure_heavy_tanks(Prepared& prepared, std::string_view name, const std::vector<GroupCompany>& starts, bool redirect) {
    auto& setup = prepared.land.start.setup;
    std::size_t placed = 0;
    for (auto& unit : setup.units) {
        if (unit.owner != 1 || unit.type_id != skirmish::type_id("Rebel_Heavy_Tank_Brigade")) continue;
        const auto& start = starts.at(placed++);
        unit.position.x = fixed_of(start.dx);
        unit.position.y = fixed_of(start.dy);
    }
    if (placed != 3) throw std::runtime_error("expected three heavy tank starts");
    auto session = take(TacticalSession::create(setup, prepared.land.content));
    const auto* movement = session.land_movement();
    if (!movement) throw std::runtime_error("no land movement");
    std::vector<EntityId> ids;
    std::map<EntityId, Vec2> origin, previous;
    std::map<EntityId, double> travel;
    for (const auto& member : movement->members()) {
        if (!core::iequals(member.source.type, "T4B_Tank")) continue;
        const auto id = movement->squads()[member.squad].object;
        ids.push_back(id);
        origin[id] = previous[id] = member.position;
    }
    std::sort(ids.begin(), ids.end());
    if (ids.size() != 3 || origin.size() != 3) throw std::runtime_error("expected three separate T4-B squads");
    const sim::InlineExecutor serial;
    std::uint64_t sequence = 1;
    Vec2 goal{fixed_of(2550), fixed_of(2320)};
    for (std::uint64_t tick = 0; tick <= 2400; ++tick) {
        if (tick == 5 || (redirect && (tick == 335 || tick == 405))) {
            if (tick == 335) goal = {fixed_of(1130), fixed_of(1600)};
            if (tick == 405) goal = {fixed_of(2700), fixed_of(2790)};
            must(session.submit(PlayerCommand{{tick, 1, sequence++}, ids, MovePayload{{goal.x, goal.y, {}}}}));
        }
        static_cast<void>(take(session.step(serial)));
        for (const auto& m : movement->members()) {
            const auto& s = movement->squads()[m.squad];
            const auto id = s.object;
            if (!origin.contains(id)) continue;
            travel[id] += planar(previous[id], m.position);
            previous[id] = m.position;
            if (tick == 330 && name != "wide") {
                // At 10.9 seconds the slowest original tank had moved 299 units.
                // Before the repair even the fastest had moved only 205 at tick 330.
                expect(planar(origin.at(id), m.position) > 250.0,
                    std::string(name) + " tank " + std::to_string(id) + " keeps pace on the first stretch");
                // In both observations the western tank took the left track, the northern
                // tank followed behind, and the southern tank took the right track.
                const auto start = origin.at(id);
                const auto slot = s.formation_slot;
                if (start.x == fixed_of(starts[0].dx)) expect(slot.y < Fixed{}, "western tank takes the left slot");
                else if (start.y == fixed_of(starts[1].dy)) expect(slot.x < Fixed{}, "northern tank takes the rear slot");
                else expect(slot.y > Fixed{}, "southern tank takes the right slot");
            }
            if (tick != 0 && tick != 30 && tick != 120 && tick != 330 && tick != 390 && tick != 450
                && tick != 600 && tick != 1200 && tick != 2400) continue;
            std::cout << "TANK," << name << ',' << tick << ',' << id << ',' << real(m.position.x) << ',' << real(m.position.y)
                << ',' << real(m.facing) << ',' << travel[id] << ',' << planar(origin[id], m.position) << ',' << planar(m.position, goal)
                << ',' << order_name(s.order) << ',' << s.next_node << '/' << s.path.nodes.size() << ',' << s.temporary_next
                << '/' << s.temporary_path.nodes.size() << ',' << s.yielding_to << ',' << m.terrain_blocked << ',' << m.collision_lock
                << ',' << real(s.formation_slot.x) << ',' << real(s.formation_slot.y);
            for (const auto& c : movement->contacts()) {
                if (c.first != id && c.second != id && c.first != m.object && c.second != m.object) continue;
                std::cout << ',' << c.first << '-' << c.second << '/' << contact_kind_name(c.kind) << '/' << contact_state_name(c.state)
                    << '/' << c.route_actor << '/' << static_cast<int>(c.search_passes);
            }
            std::cout << '\n';
        }
    }
}

int installed(const std::string_view only, const std::string_view battery_map = {},
    const std::string_view battery_selection = {}) {
    for (std::size_t at = 0; at < only.size();) {
        auto end = only.find(',', at);
        if (end == std::string_view::npos) end = only.size();
        if (end > at) g_only.insert(std::string(only.substr(at, end - at)));
        at = end + 1;
    }
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return 77; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    if (battery_map.empty()) take(skirmish::land_setup_maps(filesystem, loaded.catalog));
    std::vector<std::string> lobby;
    for (const auto& entry : skirmish::setup_factions(loaded.catalog)) lobby.push_back(entry.name);
    expect(lobby.size() >= 2, "the catalog has two playable lobby factions");
    if (lobby.size() < 2) return checks.finish();
    scene::VfsAssetCache cache(filesystem);

    const auto prepare = [&](const std::string& map_path, const std::string& first, const std::string& second, std::optional<bool> pre_built,
        const std::string_view company_name = {}, const std::vector<GroupCompany>* group = nullptr) -> std::unique_ptr<Prepared> {
        auto prepared = std::make_unique<Prepared>();
        auto& fixture = prepared->fixture;
        fixture.map = map_path; fixture.seed = battery_map.empty() ? 5163 : 0;
        fixture.slots = {{1, first, 0, true, {}}, {2, second, 1, true, {}}};
        units::UnitTables empty;
        const auto discovered = take(skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, empty));
        fixture.map_sha256 = discovered.common.map_sha256;
        fixture.match = discovered.common.match_defaults;
        if (pre_built) fixture.match->pre_built_base = *pre_built;
        units::LoadInput load;
        load.domain = BattleDomain::land; load.catalog = &loaded.catalog;
        load.filesystem = &filesystem; const auto access = cache.access(); load.model = access.model;
        std::set<std::string> requested;
        for (const auto& slot : fixture.slots) {
            const auto faction = std::find_if(discovered.factions.begin(), discovered.factions.end(),
                [&](const auto& row) { return row.faction == slot.faction; });
            if (faction != discovered.factions.end()) requested.insert(faction->forces.begin(), faction->forces.end());
        }
        if (!company_name.empty()) requested.emplace(company_name);
        if (group) for (const auto& entry : *group) requested.emplace(entry.type);
        if (requested.empty()) return nullptr;
        load.types.assign(requested.begin(), requested.end());
        prepared->tables = take(units::load_unit_tables(load));
        for (const auto& company : prepared->tables.land_companies)
            for (const auto& member : company.members) requested.insert(member.type);
        load.types.assign(requested.begin(), requested.end());
        prepared->tables = take(units::load_unit_tables(load));
        prepared->inputs = take(skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, prepared->tables));
        if (group) {
            for (auto& side : prepared->inputs.factions) {
                if (side.faction == first) {
                    side.forces.clear();
                    for (const auto& entry : *group) side.forces.emplace_back(entry.type);
                }
                if (side.faction == second) side.forces.clear();
            }
        } else if (!company_name.empty()) {
            for (auto& side : prepared->inputs.factions) {
                if (side.faction == first) side.forces = {std::string(company_name)};
                if (side.faction == second) side.forces.clear();
            }
        }
        const auto gates = take(skirmish::authored_land_content_inputs(prepared->tables));
        prepared->land = take(skirmish::build_land_start(fixture, prepared->inputs, gates));
        return prepared;
    };

    // The stock Naboo land map, the Empire (player 1) against the Rebels, as the owner plays it.
    const std::string naboo_path = "data/art/maps/_mp_land_naboo.ted";
    const auto lobby_name = [&](const std::string_view wanted) {
        for (const auto& name : lobby) if (core::to_lower(name).find(wanted) != std::string::npos) return name;
        return std::string();
    };
    const std::string first = lobby_name("empire"), second = lobby_name("rebel");
    expect(!first.empty() && !second.empty(), "the lobby lists the Empire and the Rebels");
    if (first.empty() || second.empty()) return checks.finish();
    if (battery_selection == "heavy_tanks") {
        constexpr std::string_view type = "Rebel_Heavy_Tank_Brigade";
        const std::vector<GroupCompany> close{{type, 840, 2554}, {type, 890, 2578}, {type, 882, 2530}};
        const std::vector<GroupCompany> wide{{type, 790, 2554}, {type, 940, 2630}, {type, 920, 2470}};
        auto prepared = prepare("data/art/maps/_mp_land_alderaan.ted", second, first, true, {}, &close);
        if (!prepared) throw std::runtime_error("could not load the Alderaan tank roster");
        // Each squad in the stock brigade contains one tank. Give each its own root to stage
        // the three measured positions instead of starting in the automatic side-by-side row.
        for (auto& binding : prepared->land.content.land.companies) {
            if (!core::iequals(binding.company.id, type)) continue;
            if (binding.members.size() != 3) throw std::runtime_error("expected a three-tank brigade");
            binding.members.resize(1);
            binding.company.members.resize(1);
            binding.company.locomotion.resize(1);
            if (!binding.company.member_garrisons.empty()) binding.company.member_garrisons.resize(1);
        }
        measure_heavy_tanks(*prepared, "recording", close, true);
        measure_heavy_tanks(*prepared, "single_order", close, false);
        measure_heavy_tanks(*prepared, "wide", wide, false);
        return checks.finish();
    }
    if (battery_selection == "tank_contacts") {
        const auto naboo = prepare(naboo_path, first, second, true, "Imperial_Armor_Group");
        if (!naboo) throw std::runtime_error("could not load the stock Naboo tank company");
        check_vehicle_orders(*naboo, "M1_Repulsor_Tank", {{fixed_of(2360), fixed_of(3520)}, {fixed_of(2500), fixed_of(3400)},
                                   {fixed_of(1440), fixed_of(3640)}});
        return checks.finish();
    }
    if (battery_selection == "reinforcement_point") {
        const auto prepared = prepare(naboo_path, first, second, std::nullopt);
        if (!prepared) throw std::runtime_error("cannot start the Naboo capture fixture");
        run_capture_point_order(*prepared);
        return checks.finish();
    }
    if (battery_selection == "shield_slot") {
        const auto prepared = prepare(naboo_path, first, second, std::nullopt, "Imperial_Stormtrooper_Squad");
        if (!prepared) throw std::runtime_error("cannot start the Naboo shield slot fixture");
        run_shield_slot_capture(*prepared);
        return checks.finish();
    }
    if (battery_selection == "group") {
        for (const auto& group : group_cases()) {
            if (group.map != battery_map && battery_map != "all") continue;
            const auto field = std::find_if(land_path_battery::maps.begin(), land_path_battery::maps.end(),
                [&](const auto& map) { return map.name == group.map; });
            const auto file = "data/art/maps/_mp_land_" + std::string(group.map) + ".ted";
            const auto prepared = group.companies.empty() ? prepare(file, first, second, true)
                                                          : prepare(file, first, second, true, {}, &group.companies);
            if (!prepared) throw std::runtime_error("group roster failed for " + std::string(group.name));
            run_group_trace(*prepared, group, *field, 6000);
        }
        return checks.finish();
    }
    if (!battery_map.empty() && battery_selection != "scout_corners") {
        const auto field = std::find_if(land_path_battery::maps.begin(), land_path_battery::maps.end(),
            [&](const auto& map) { return map.name == battery_map; });
        if (field == land_path_battery::maps.end()) throw std::runtime_error("unknown path battery map");
        const auto file = "data/art/maps/_mp_land_" + std::string(field->name) + ".ted";
        const bool smoke = battery_selection == "smoke";
        if (smoke) {
            const std::vector<GroupCompany> walkers{{"Imperial_Heavy_Assault_Company", 0, 0},
                {"Imperial_Heavy_Scout_Squad", 0, 0}, {"Imperial_Artillery_Corp", 0, 0}};
            const auto stock = prepare(file, first, second, true, {}, &walkers);
            if (!stock) throw std::runtime_error("missing stock walker companies");
            auto probe = take(TacticalSession::create(stock->land.start.setup, stock->land.content));
            const auto* movement = probe.land_movement();
            if (!movement) throw std::runtime_error("missing stock walker movement");
            const auto check_start = [&](std::string_view type, int degrees, bool restricted) {
                for (const auto& member : movement->members()) {
                    if (!core::iequals(member.source.type, type)) continue;
                    expect(member.profile.close_enough_angle == Fixed::from_ratio(degrees, 360).value()
                        && member.walker_needs_start_turn(Fixed::from_ratio(1, 2).value(), Fixed{}) == restricted,
                        std::string(type) + " uses its effective move-start angle");
                    return;
                }
                throw std::runtime_error("missing stock walker " + std::string(type));
            };
            check_start("AT_AT_Walker", 30, true);
            check_start("AT_ST_Walker", 180, false);
            check_start("SPMAT_Walker", 45, true);
            const std::vector<GroupCompany> idle{{"Imperial_Artillery_Corp", 0, 0}, {"Imperial_Stormtrooper_Squad", 0, 0}};
            const auto among = prepare(file, first, second, true, {}, &idle);
            if (!among) throw std::runtime_error("missing stock SPMA-T and stormtrooper companies");
            check_idle_infantry_between_walkers(*among, *field, 35, 15, true);
            check_idle_infantry_between_walkers(*among, *field, -35, 15, false);
            check_idle_infantry_between_walkers(*among, *field, 35, -40, false);
        }
        const auto& companies = land_path_battery::companies;
        if (!smoke && std::find(companies.begin(), companies.end(), battery_selection) == companies.end())
            throw std::runtime_error("unknown path battery company: " + std::string(battery_selection));
        for (const auto name : companies) {
            if (smoke && name != land_path_battery::companies[0] && name != land_path_battery::companies[1]) continue;
            if (!smoke && name != battery_selection) continue;
            const auto prepared = prepare(file, first, second, true, name);
            if (!prepared) throw std::runtime_error("stock path battery roster failed for " + std::string(name));
            run_path_battery(*prepared, *field, name, smoke);
        }
        return checks.finish();
    }

    if (battery_selection == "scout_corners") {
        const std::string company = "Imperial_Light_Scout_Squad";
        const auto naboo = prepare(naboo_path, first, second, true, company);
        const auto tatooine = prepare("data/art/maps/_mp_land_tatooine.ted", first, second, true, company);
        const auto endor = prepare("data/art/maps/_mp_land_endor.ted", first, second, true, company);
        if (!naboo || !tatooine || !endor) throw std::runtime_error("could not load the stock scout company");
        // Stage the lead squad at the same start as the retail Endor order and the three-map battery.
        auto& setup_units = endor->land.start.setup.units;
        const auto roster = std::find_if(endor->land.start.units.begin(), endor->land.start.units.end(), [&](const auto& unit) {
            return unit.state.owner == 1 && core::iequals(unit.type, company);
        });
        if (roster == endor->land.start.units.end()) throw std::runtime_error("missing Endor scout company");
        const auto staged = std::find_if(setup_units.begin(), setup_units.end(), [&](const auto& unit) {
            return unit.entity_id == roster->state.entity_id;
        });
        if (staged == setup_units.end()) throw std::runtime_error("missing Endor scout setup");
        staged->position.x = fixed_of(1020);
        staged->position.y = fixed_of(3140);
        // Retail settled 29.44 units from this blocked Endor click (at 1699.9,3798.3); with the engine terrain bits and the
        // authored one-cell grid the scout ends at (1700,3800), 28.28 away.
        check_vehicle_orders(*endor, "Scout_Trooper", {{fixed_of(1680), fixed_of(3820)}}, 30.0);
        // The Naboo click is an Impassable cell (raw 256) that the Hover class excludes; the unique nearest admitted centre is
        // (2040,3780), 160 units south, and the scout settles there.
        check_vehicle_orders(*naboo, "Scout_Trooper", {{fixed_of(2040), fixed_of(3940)}}, 160.0);
        check_vehicle_orders(*tatooine, "Scout_Trooper", {{fixed_of(1520), fixed_of(1080)}, {fixed_of(1480), fixed_of(2280)}});
        return checks.finish();
    }

    std::ostringstream report;
    report << "# #5163 land move order measurement\n\n";
    const sim::InlineExecutor serial;
    const std::vector<bool> bases{true, false};
    for (const bool pre_built : bases) {
        std::unique_ptr<Prepared> prepared;
        prepared = prepare(naboo_path, first, second, pre_built);
        expect(prepared != nullptr, "the stock Naboo land map starts both factions with land forces");
        if (!prepared) return checks.finish();
        auto probe = take(TacticalSession::create(prepared->land.start.setup, prepared->land.content));
        const auto* movement = probe.land_movement();
        const auto* occupancy = probe.land_occupancy();
        expect(movement && occupancy, "the session has a land movement and an occupancy");
        if (!movement || !occupancy) return checks.finish();
        std::vector<MSquad> squads;
        const auto all_squads = movement->squads();
        for (std::size_t index = 0; index < all_squads.size(); ++index) {
            const auto unit = probe.unit_state(all_squads[index].object);
            if (!unit || unit->owner != 1 || all_squads[index].maximum_speed <= Fixed{}) continue;
            MSquad squad;
            squad.id = all_squads[index].object; squad.position = all_squads[index].position; squad.generic = all_squads[index].generic_team;
            for (const auto& member : movement->members())
                if (member.squad == index) { squad.type = member.source.type; squad.kind = std::string(units::to_string(member.source.kind)); squad.mask = member.mask; break; }
            squads.push_back(std::move(squad));
        }
        std::cout << "map " << naboo_path << ", " << first << " vs " << second << ", pre-built base " << pre_built << ": " << squads.size() << " movable squads of player 1\n";
        report << "Map `" << naboo_path << "`, " << first << " against " << second << ", pre-built base " << (pre_built ? "on" : "off") << ", " << squads.size()
               << " movable squads of player 1:";
        for (const auto& squad : squads) report << " " << squad.type << "(" << squad.kind << ")";
        report << "\n\n";
        expect(!squads.empty(), "player 1 has squads that can move");
        if (squads.empty()) continue;
        const auto& terrain = occupancy->terrain();
        const double extent_x = real(terrain.spacing()) * terrain.width(), extent_y = real(terrain.spacing()) * terrain.height();
        report << "Terrain " << terrain.width() << " x " << terrain.height() << " cells of " << real(terrain.spacing()) << ", " << extent_x << " x " << extent_y << " world units.\n\n";
        std::cout << "terrain " << terrain.width() << " x " << terrain.height() << "\n";

        // Pads: occupied (with a building or construction) and empty, with a body row (the build pads proper).
        struct PadInfo { EntityId id{}; Vec2 position{}; bool occupied{}; };
        std::vector<PadInfo> pads;
        for (const auto& [id, state] : probe.pads()) {
            const auto unit = probe.unit_state(id);
            if (!unit) continue;
            const auto has_body = std::any_of(prepared->land.content.land.pad_bodies.begin(), prepared->land.content.land.pad_bodies.end(),
                [&](const auto& entry) { return entry.type == unit->type_id; });
            if (!has_body) continue;
            pads.push_back({id, {unit->position.x, unit->position.y}, state.constructed != 0 || state.under_construction != 0});
        }
        const auto buildings = std::count_if(pads.begin(), pads.end(), [](const PadInfo& pad) { return pad.occupied; });
        report << "Pads with a body: " << pads.size() << " (" << buildings << " built or under construction).\n\n";

        MRng rng{5163ULL + (pre_built ? 1 : 2)};
        const auto admitted = [&](const Vec2 point, const std::uint32_t mask) {
            const auto column = land_cell_of(point.x, terrain.spacing(), terrain.width()), row = land_cell_of(point.y, terrain.spacing(), terrain.height());
            return column && row && terrain.admits(*column, *row, mask);
        };
        const auto near_blocked = [&](const Vec2 point, const std::uint32_t mask, const int reach) {
            const auto column = land_cell_of(point.x, terrain.spacing(), terrain.width()), row = land_cell_of(point.y, terrain.spacing(), terrain.height());
            if (!column || !row) return false;
            for (int dy = -reach; dy <= reach; ++dy)
                for (int dx = -reach; dx <= reach; ++dx) {
                    const auto cx = static_cast<std::int64_t>(*column) + dx, cy = static_cast<std::int64_t>(*row) + dy;
                    if (cx < 0 || cy < 0 || cx >= terrain.width() || cy >= terrain.height()) continue;
                    if (!terrain.admits(static_cast<std::uint32_t>(cx), static_cast<std::uint32_t>(cy), mask)) return true;
                }
            return false;
        };
        const auto random_point = [&] { return Vec2{fixed_of(rng.unit() * extent_x), fixed_of(rng.unit() * extent_y)}; };
        const auto pad_distance = [&](const Vec2 point) {
            double best = 1e18;
            for (const auto& pad : pads) best = std::min(best, planar(pad.position, point));
            return best;
        };
        // One goal for `category` seen from `lead`.
        const auto goal_for = [&](const std::string& category, const MSquad& lead, const std::uint32_t mask) -> std::optional<Vec2> {
            const auto from = lead.position;
            const auto nearest_pad = [&](const bool occupied, const bool farthest) -> const PadInfo* {
                const PadInfo* best = nullptr;
                for (const auto& pad : pads) {
                    if (pad.occupied != occupied) continue;
                    if (!best || (farthest ? planar(pad.position, from) > planar(best->position, from) : planar(pad.position, from) < planar(best->position, from))) best = &pad;
                }
                return best;
            };
            const auto beside = [&](const PadInfo* pad, const double offset) -> std::optional<Vec2> {
                if (!pad) return std::nullopt;
                return Vec2{fixed_of(real(pad->position.x) + offset), pad->position.y};
            };
            if (category == "open") {
                for (int attempt = 0; attempt < 400; ++attempt) {
                    const auto point = random_point();
                    const auto d = planar(point, from);
                    if (d < 120 || d > 900 || !admitted(point, mask) || near_blocked(point, mask, 3) || pad_distance(point) < 100) continue;
                    return point;
                }
                return std::nullopt;
            }
            if (category == "pad_empty_0") return beside(nearest_pad(false, false), 0);
            if (category == "pad_empty_15") return beside(nearest_pad(false, false), 15);
            if (category == "pad_empty_40") return beside(nearest_pad(false, false), 40);
            if (category == "building_0") return beside(nearest_pad(true, false), 0);
            if (category == "building_20") return beside(nearest_pad(true, false), 20);
            if (category == "building_50") return beside(nearest_pad(true, false), 50);
            if (category == "far_building_30") return beside(nearest_pad(true, true), 30);
            if (category == "terrain_edge") {
                for (int attempt = 0; attempt < 2000; ++attempt) {
                    const auto point = random_point();
                    const auto d = planar(point, from);
                    if (d < 120 || d > 900 || !admitted(point, mask) || !near_blocked(point, mask, 1) || pad_distance(point) < 60) continue;
                    return point;
                }
                return std::nullopt;
            }
            if (category == "blocked_ground") {
                for (int attempt = 0; attempt < 2000; ++attempt) {
                    const auto point = random_point();
                    const auto d = planar(point, from);
                    if (d < 100 || d > 900 || admitted(point, mask) || pad_distance(point) < 60) continue;
                    return point;
                }
                return std::nullopt;
            }
            if (category == "across_map") {
                std::optional<Vec2> best;
                double best_distance = -1;
                for (int attempt = 0; attempt < 600; ++attempt) {
                    const auto point = random_point();
                    if (!admitted(point, mask) || near_blocked(point, mask, 2)) continue;
                    const auto d = planar(point, from);
                    if (d > best_distance) { best_distance = d; best = point; }
                }
                return best;
            }
            return std::nullopt;
        };

        std::vector<EntityId> infantry, vehicles, everything;
        for (const auto& squad : squads) {
            everything.push_back(squad.id);
            (squad.kind == "infantry" ? infantry : vehicles).push_back(squad.id);
        }
        // A command names its units in strictly increasing order.
        for (auto* list : {&infantry, &vehicles, &everything}) std::sort(list->begin(), list->end());
        const auto find_squad = [&](const EntityId id) -> const MSquad& {
            return *std::find_if(squads.begin(), squads.end(), [&](const MSquad& s) { return s.id == id; });
        };
        const std::vector<std::string> categories = {"open", "pad_empty_0", "pad_empty_15", "pad_empty_40", "building_0", "building_20", "building_50",
            "far_building_30", "terrain_edge", "blocked_ground", "across_map"};
        const std::size_t isolated = pre_built ? 66 : 33;
        std::vector<MScenario> scenarios;
        std::size_t single_index = 0;
        for (std::size_t i = 0; i < isolated; ++i) {
            const auto& category = categories[i % categories.size()];
            MIssue issue;
            issue.category = category;
            switch (i % 6) {
            case 0: case 1: case 2: {
                const auto& squad = squads[single_index++ % squads.size()];
                issue.ids = {squad.id}; issue.selection = squad.kind == "infantry" ? "single_infantry" : "single_vehicle_or_hero";
                break;
            }
            case 3: issue.ids = infantry.size() > 1 ? infantry : everything; issue.selection = infantry.size() > 1 ? "group_infantry" : "group_all"; break;
            case 4: issue.ids = vehicles.size() > 1 ? vehicles : everything; issue.selection = vehicles.size() > 1 ? "group_vehicles" : "group_all"; break;
            default: issue.ids = everything; issue.selection = "group_all"; break;
            }
            std::uint32_t mask = ~0U;
            for (const auto id : issue.ids) mask &= find_squad(id).mask;
            if (mask == 0) mask = find_squad(issue.ids.front()).mask;
            const auto goal = goal_for(category, find_squad(issue.ids.front()), mask);
            if (!goal) continue;
            issue.goal = *goal;
            MScenario scenario;
            scenario.name = "iso" + std::to_string(i);
            scenario.issues.push_back(std::move(issue));
            scenarios.push_back(std::move(scenario));
        }
        // Re-orders while walking: two open-ground clicks 3 s apart, judged against the second.
        const std::size_t reorders = pre_built ? 12 : 6;
        for (std::size_t i = 0; i < reorders; ++i) {
            const auto& squad = squads[(single_index++) % squads.size()];
            const auto a = goal_for("open", squad, squad.mask), b = goal_for("open", squad, squad.mask);
            if (!a || !b) continue;
            MScenario scenario;
            scenario.name = "reorder" + std::to_string(i);
            MIssue one; one.tick = 0; one.ids = {squad.id}; one.goal = *a; one.category = "reorder_first"; one.selection = "single_reorder";
            MIssue two; two.tick = 90; two.ids = {squad.id}; two.goal = *b; two.category = "reorder"; two.selection = "single_reorder";
            scenario.issues = {one, two};
            scenarios.push_back(std::move(scenario));
        }
        // A whole army sent out at once, one order per squad on consecutive ticks to open ground.
        const std::size_t armies = pre_built ? 6 : 3;
        for (std::size_t i = 0; i < armies; ++i) {
            MScenario scenario;
            scenario.name = "army" + std::to_string(i);
            std::uint64_t tick = 0;
            for (const auto& squad : squads) {
                const auto goal = goal_for("open", squad, squad.mask);
                if (!goal) continue;
                MIssue issue; issue.tick = tick++; issue.ids = {squad.id}; issue.goal = *goal; issue.category = "all_squads_at_once"; issue.selection = "single_concurrent";
                scenario.issues.push_back(std::move(issue));
            }
            scenarios.push_back(std::move(scenario));
        }
        if (g_sample) {
            // The regression sample: group orders of the infantry squads and single orders, to legal clicks on open ground, beside
            // an empty pad and beside terrain edges.
            scenarios.clear();
            if (pre_built) {
                const std::vector<Vec2> sample_buildings{{fixed_of(938.2), fixed_of(3263.1)},
                    {fixed_of(900.4), fixed_of(3967.9)}};
                for (std::size_t i = 0; i < sample_buildings.size(); ++i) {
                    MIssue issue;
                    issue.ids = {squads[i % squads.size()].id}; issue.goal = sample_buildings[i];
                    issue.category = "building_centre"; issue.selection = "single_infantry";
                    MScenario scenario;
                    scenario.name = "sample_building" + std::to_string(i);
                    scenario.issues.push_back(std::move(issue));
                    scenarios.push_back(std::move(scenario));
                }
            } else {
                const std::vector<std::string> group_clicks = {"open", "open", "open", "open", "pad_empty_40", "pad_empty_15", "terrain_edge", "terrain_edge"};
                const std::vector<std::string> single_clicks = {"open", "open", "open", "open", "pad_empty_40", "terrain_edge", "terrain_edge", "terrain_edge"};
                for (std::size_t i = 0; i < group_clicks.size() + single_clicks.size(); ++i) {
                    const bool group = i < group_clicks.size();
                    const auto& category = group ? group_clicks[i] : single_clicks[i - group_clicks.size()];
                    MIssue issue;
                    issue.category = category;
                    if (group) {
                        issue.ids = infantry.size() > 1 ? infantry : everything;
                        issue.selection = "group_infantry";
                    } else {
                        const auto& squad = squads[single_index++ % squads.size()];
                        issue.ids = {squad.id};
                        issue.selection = "single_infantry";
                    }
                    std::uint32_t mask = ~0U;
                    for (const auto id : issue.ids) mask &= find_squad(id).mask;
                    if (mask == 0) mask = find_squad(issue.ids.front()).mask;
                    const auto goal = goal_for(category, find_squad(issue.ids.front()), mask);
                    if (!goal) continue;
                    issue.goal = *goal;
                    MScenario scenario;
                    scenario.name = "sample" + std::to_string(i);
                    scenario.issues.push_back(std::move(issue));
                    scenarios.push_back(std::move(scenario));
                }
                // The three stock clicks compared with retail in #7233; judge the installed endpoint, not a fixed offset.
                const std::vector<Vec2> blocked_clicks{{fixed_of(722.2), fixed_of(3317.3)},
                    {fixed_of(694.2), fixed_of(3623.8)}, {fixed_of(1166.8), fixed_of(2802.0)}};
                for (std::size_t i = 0; i < blocked_clicks.size(); ++i) {
                    MIssue issue;
                    issue.ids = {squads[i % squads.size()].id}; issue.goal = blocked_clicks[i];
                    issue.category = "blocked_ground"; issue.selection = "single_infantry";
                    MScenario scenario;
                    scenario.name = "sample_blocked" + std::to_string(i);
                    scenario.issues.push_back(std::move(issue));
                    scenarios.push_back(std::move(scenario));
                }
            }
        }
        std::vector<MRun> results;
        std::size_t scenario_errors = 0;
        for (const auto& scenario : scenarios) {
            MRun result;
            if (!g_only.empty() && !g_only.count(scenario.name)) { results.push_back(std::move(result)); continue; }
            try { result = run_scenario(*prepared, serial, scenario, 4500); }
            catch (const std::exception& error) {
                // A refused command or a session error ends this scenario only; the run goes on and says so.
                ++scenario_errors;
                std::cout << scenario.name << ": ERROR " << error.what() << '\n';
                report << "Scenario " << scenario.name << " ended with an error: " << error.what() << "\n\n";
            }
            std::size_t fails = 0;
            for (const auto& outcome : result.outcomes) if (outcome.klass == "fail") ++fails;
            std::cout << scenario.name << ": " << result.outcomes.size() << " squads, " << fails << " failed\n";
            results.push_back(std::move(result));
        }
        // The first issue of a re-order is context only: judge the second.
        for (std::size_t s = 0; s < results.size(); ++s) {
            auto& outcomes = results[s].outcomes;
            outcomes.erase(std::remove_if(outcomes.begin(), outcomes.end(), [&](const MOutcome& o) { return results[s].issues[o.issue].category == "reorder_first"; }), outcomes.end());
        }
        std::ostringstream table;
        tabulate(table, std::string("Pre-built base ") + (pre_built ? "on" : "off"), scenarios, results);
        report << table.str();
        std::cout << table.str();
        expect(!results.empty(), "the measurement ran at least one scenario");
        if (g_sample) {
            // Thresholds (#5163): no session error; every squad of a group order leaves its start and ends within the formation
            // radius (150) of the legal click; single orders fail no more often than the measured 10%.
            constexpr double formation_radius = 150.0;
            // Retail group moves end 235-262 units from the click (retail capture run 6, stock Naboo, debug build, one seed; see
            // out/ls/retail-7233-7234/RESULT.md). 270 is that envelope, provisional until #7234 settles the formation spread.
            constexpr double group_slot_envelope = 270.0;
            expect(scenario_errors == 0, "no sample scenario ended with a session error");
            std::size_t group_squads = 0, group_fail = 0, single_squads = 0, single_fail = 0, group_known_remainder = 0, building_squads = 0;
            for (const auto& result : results)
                for (const auto& outcome : result.outcomes) {
                    const auto& issue = result.issues[outcome.issue];
                    if (issue.category == "building_centre") {
                        ++building_squads;
                        expect(outcome.moved > 20.0 && outcome.stopped && outcome.final_admitted && outcome.d_placed_final <= outcome.tolerance
                            && outcome.cause.find("refused") == std::string::npos
                            && outcome.cause.find("never_installed") == std::string::npos
                            && outcome.cause.find("search_found_no_route") == std::string::npos,
                            "a building-centre order reaches its route end outside the occupied footprint");
                        continue;
                    }
                    if (issue.category == "blocked_ground") {
                        expect(outcome.moved > 20.0 && outcome.d_placed_final <= outcome.tolerance
                            && outcome.cause.find("refused") == std::string::npos
                            && outcome.cause.find("never_installed") == std::string::npos
                            && outcome.cause.find("search_found_no_route") == std::string::npos,
                            "a blocked click installs and reaches an admissible route end");
                        continue;
                    }
                    if (!issue.legal_point) continue;
                    // A group squad passes when it moved and ends within the formation radius of the click, or when it moved and stands at
                    // its own formation slot (within its arrival tolerance) and that slot lies within the retail group envelope of the
                    // click. A squad that stops short of its slot fails (the early stop of #5163).
                    const bool at_own_slot = outcome.d_placed_final <= outcome.tolerance && outcome.d_goal_final <= group_slot_envelope;
                    const bool good = outcome.moved > 20.0 && (outcome.d_goal_final <= formation_radius
                        || (issue.selection == "group_infantry" && at_own_slot));
                    // Named known remainder (#7234, formation slots placed far from the click): a group order to a click next to an
                    // obstacle. Retail's own group moves also end 235-262 units from the click (retail capture run 6, stock Naboo,
                    // out/ls/retail-7233-7234/RESULT.md), so these are listed, not judged; the 150 limit stays for open ground.
                    if (issue.selection == "group_infantry" && issue.goal_class == "near_obstacle") {
                        ++group_known_remainder;
                        if (!good) std::cout << "sample known remainder (#7234): squad " << outcome.squad << " " << issue.category << " moved "
                            << outcome.moved << " final " << outcome.d_goal_final << " from the click\n";
                        continue;
                    }
                    if (issue.selection == "group_infantry") { ++group_squads; if (!good) ++group_fail; }
                    else { ++single_squads; if (!good) ++single_fail; }
                    if (!good) std::cout << "sample miss: squad " << outcome.squad << " " << issue.selection << " " << issue.category << " moved "
                        << outcome.moved << " final " << outcome.d_goal_final << " from the click (" << outcome.cause << ")\n";
                }
            if (pre_built) {
                expect(building_squads == 2, "both stock building-centre orders were measured");
                continue;
            }
            std::cout << "sample group squads next to an obstacle (known remainder, not judged): " << group_known_remainder << '\n';
            expect(group_squads > 0 && single_squads > 0, "the sample ordered group and single squads to legal clicks");
            expect(group_fail == 0, "every squad of a group order moves and ends within the formation radius of the click");
            expect(single_fail * 10 <= single_squads, "single orders fail no more than 10% of the time");
        }
    }
    if (const auto path = testing::environment("EAWR_LS_MEASURE_OUT"); path && !path->empty()) {
        std::ofstream file(*path, std::ios::binary);
        file << report.str();
        std::cout << "report written to " << *path << '\n';
    }
    return checks.finish();
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--tank-contacts") return installed({}, "naboo", "tank_contacts");
        if (argc == 2 && std::string_view(argv[1]) == "--scout-corners") return installed({}, "naboo", "scout_corners");
        if (argc == 4 && std::string_view(argv[1]) == "--path-battery")
            return installed({}, argv[2], argv[3]);
        if (argc >= 3 && std::string_view(argv[1]) == "--installed" && std::string_view(argv[2]) == "--sample") {
            g_sample = true;
            return installed(std::string_view());
        }
        if (argc >= 2 && std::string_view(argv[1]) == "--installed") return installed(argc >= 3 ? std::string_view(argv[2]) : std::string_view());
        std::cout << "SKIPPED: the land order measurement needs --installed\n";
        return 77;
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
