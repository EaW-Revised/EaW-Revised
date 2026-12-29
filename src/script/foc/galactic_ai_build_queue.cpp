#include "ai_engine_internal.hpp"
#include "galactic_ai_actions.hpp"
#include "galactic_ai_funding.hpp"
#include "galactic_ai_world.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <vector>

// WGA-521..524: which planet builds an ordinary purchase of a galactic plan. The estimate that chose the roster names no planet
// for it. The purchase waits as a request; each planet build queue of the player takes a turn about once a second, bids for the
// requests it could start and takes one that named it. A queue with work left never bids for a request the goal can already
// pay, so the units of one goal spread over the free planets. A structure waits in the queue of its goal's target only; when the
// goal has no planet it waits for any planet, like a unit.
namespace eawr::script::foc::ai {
using namespace engine_internal;
namespace {
namespace gc = sim::galactic;
template<class T> T required(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
struct Request {
    std::size_t index{};
    std::uint64_t goal{};
    gc::PlanetId target{};
    std::uint64_t proposal_frame{};
    Real time_estimate{};
    math::Fixed cost;
    GalacticBuildSites sites; // of the planets whose turn is due
};
const GalacticBuildSite* site_at(const GalacticBuildSites& sites, gc::PlanetId planet) {
    const auto at = std::lower_bound(sites.sites.begin(), sites.sites.end(), planet, [](const auto& row, auto id) { return row.planet < id; });
    return at != sites.sites.end() && at->planet == planet ? &*at : nullptr;
}
// WGA-521: a queue's turns are more than one second apart. The original draws the first turn of every queue at random within the
// first second; here a fixed offset per planet and queue spreads them, so no draw and no saved table is needed (project choice).
constexpr std::uint64_t turn_frames = gc::galactic_frames_per_second + 1;
bool queue_turn(gc::PlanetId planet, std::size_t channel, std::uint64_t last, std::uint64_t now) {
    const auto offset = (static_cast<std::uint64_t>(planet) * 2 + channel) * 7 % turn_frames;
    return (last + offset) / turn_frames != (now + offset) / turn_frames;
}
} // namespace

// WGA-351: at once, whatever the other purchases of the TaskForce do, or its plan can end as a success. Something is left while the
// TaskForce has an open task, a finished one whose unit it still holds, a finished result that never joins, or a unit no task brought.
// A unit whose own task failed does not count.
void Engine::signal_production_failed(const PlayerAi& player, const BuildTask& task) {
    const auto* force = taskforce(task.taskforce);
    const auto* running = force ? plan(force->plan) : nullptr;
    if (!running) return;
    emit_call(*running, *force, "Production_Failed", {Value{authoritative::Handle{handle_type, task.type}}});
    const auto holds = [&](sim::EntityId unit) { return std::find(force->units.begin(), force->units.end(), unit) != force->units.end(); };
    const bool left = std::any_of(player.tasks.begin(), player.tasks.end(), [&](const BuildTask& other) {
        return other.taskforce == force->id && !other.failed && (!other.finished || !other.joined || holds(other.object));
    }) || std::any_of(force->units.begin(), force->units.end(), [&](sim::EntityId unit) {
        return std::none_of(player.tasks.begin(), player.tasks.end(), [&](const BuildTask& other) {
            return other.taskforce == force->id && other.object == unit; });
    });
    if (!left) signal_no_units(*force);
}

// WGA-341/345: a purchase beyond the one the proposal paid for gets the plain price of its type out of the goal's money, once, when its
// request opens; the planet queues read that money for their bids. What the goal has not given out can go below zero. `allocated` is
// saved, so a later service or a load does not repeat it. A failed purchase keeps it, as in the original.
void Engine::give_extra_price(PlayerAi& player, BuildTask& task, const Plan& running) {
    if (task.allocated) return;
    task.allocated = true;
    mark_galactic_tasks_changed();
    if (plans_[running.definition].magic) return;
    auto* funding = dynamic_cast<GalacticFunding*>(player.galactic_funding.get());
    const auto* actions = dynamic_cast<const galactic_ai::NativeActions*>(host_->galactic_execution.get());
    if (!funding || !actions) throw std::runtime_error("an extra galactic purchase requires its funding and price owners");
    const auto given = funding->allocate_resources(player.player, running.goal, required(actions->generic_build_cost(task.type)));
    if (!given) throw std::runtime_error(given.error().message);
}

bool Engine::start_galactic_build(PlayerAi& player, BuildTask& task, const Plan& running, const sim::EntityId producer) {
    galactic_ai::ActionRequest request;
    request.kind = plans_[running.definition].magic ? galactic_ai::ActionKind::magic : galactic_ai::ActionKind::produce;
    request.player = player.player; request.plan = running.id;
    request.taskforce = task.taskforce; request.block = task.block;
    request.type = task.type; request.target = producer;
    if (!request.target || !host_->galactic_execution->supports(request.kind)) return false;
    const auto admitted = required(host_->galactic_execution->admit(request));
    if (!admitted.admitted || !admitted.request) return false;
    task.completion = admitted.request; task.issued = static_cast<std::uint64_t>(frame_);
    task.state_entered = task.issued; task.request_order = 0;
    mark_galactic_tasks_changed();
    if (auto* actions = dynamic_cast<galactic_ai::NativeActions*>(host_->galactic_execution.get()); actions && request.kind == galactic_ai::ActionKind::produce) {
        const auto purchase = actions->purchases().find(task.completion);
        if (purchase == actions->purchases().end()) throw std::runtime_error("accepted task has no producer association");
        task.associated_producer = purchase->second.producer;
    }
    task.acknowledged = true; // admission, never a completion signal
    record(&running, player.player, "build_admitted", std::to_string(admitted.request));
    return true;
}

std::set<std::size_t> Engine::service_galactic_build_queues(PlayerAi& player) {
    std::set<std::size_t> waiting;
    auto* actions = dynamic_cast<galactic_ai::NativeActions*>(host_->galactic_execution.get());
    auto* funding = dynamic_cast<GalacticFunding*>(player.galactic_funding.get());
    if (!galactic_build_sites_ || !actions || !funding) return waiting;
    const auto now = static_cast<std::uint64_t>(frame_);
    std::vector<Request> requests;
    std::uint64_t last = now, order{};
    for (std::size_t index = 0; index < player.tasks.size(); ++index) {
        auto& task = player.tasks[index];
        order = std::max(order, task.request_order); // a request that still looks for a ship (source 0) has its place too
        if (task.source != 2 || task.completion || task.finished || task.galactic_assembly != BuildTask::GalacticAssembly::none) continue;
        const auto* force = taskforce(task.taskforce); const auto* running = force ? plan(force->plan) : nullptr;
        if (!running || plans_[running->definition].magic || !galactic_goal(player.player, running->goal)) continue;
        give_extra_price(player, task, *running);
        const auto* goal = find_goal(player, running->goal);
        const auto* at = goal ? target(goal->target) : nullptr;
        last = std::min(last, task.request_frame ? task.request_frame : task.state_entered);
        requests.push_back({index, running->goal, at ? at->object : 0, goal ? goal->proposal_frame : 0, goal ? goal->time_estimate : Real{}, {}, {}});
    }
    if (requests.empty()) return waiting;
    const auto completed = actions->snapshot();
    if (!completed->production()) return waiting;
    std::vector<gc::PlanetId> planets;
    for (const auto& row : completed->production()->planets)
        if (queue_turn(row.planet, 0, last, now) || queue_turn(row.planet, 1, last, now)) planets.push_back(row.planet);
    std::sort(planets.begin(), planets.end());
    for (auto& request : requests) {
        auto& task = player.tasks[request.index];
        request.sites = required(galactic_build_sites_(player.player, request.target, task.staging, task.synchronized_staging, task.type, planets));
        request.sites.forced = request.sites.forced && request.target;
        if (request.sites.forced) task.request_planet = request.target; // WGA-342: named from the start, and nothing takes it away
        request.cost = required(actions->generic_build_cost(task.type));
        task.request_frame = now;
        if (!task.request_order) task.request_order = ++order;
        waiting.insert(request.index);
    }
    const auto reservation = static_cast<std::uint64_t>(std::max<std::int64_t>(0,
        truncate(to_single(data_.constants.build_reservation_seconds * real(gc::galactic_frames_per_second)))));
    const auto task_of = [&](const Request& request) -> BuildTask& { return player.tasks[request.index]; };
    const auto open = [&](const Request& request) { return !task_of(request).completion && !task_of(request).finished; };
    const auto wait = [&](const Request& request) {
        return numeric::from_fixed(required(funding->purchase_wait(player.player, request.goal, request.cost)));
    };
    // Back to the end of the waiting list, with no planet and no score.
    const auto reset = [&](BuildTask& task, bool leaves_queue) {
        task.request_planet = 0; task.request_score = Real{}; task.request_until = 0;
        if (leaves_queue) task.request_order = ++order;
    };
    // The waiting list and every queue keep their own arrival order.
    const auto ordered = [&](auto&& keep) {
        std::vector<Request*> rows;
        for (auto& request : requests) if (open(request) && keep(request)) rows.push_back(&request);
        std::sort(rows.begin(), rows.end(), [&](const auto* a, const auto* b) { return task_of(*a).request_order < task_of(*b).request_order; });
        return rows;
    };
    for (const auto planet : planets) for (std::size_t channel = 0; channel < 2; ++channel) {
        if (!queue_turn(planet, channel, last, now)) continue;
        const auto here = [&](const Request& request) { return static_cast<std::size_t>(request.sites.channel) == channel; };
        // WGA-521: the queue's own work first, then the requests it holds.
        Real queued{}; bool busy{};
        std::set<sim::EntityId> entered;
        const auto snapshot = actions->snapshot();
        if (snapshot->production()) {
            const auto& rows = snapshot->production()->planets;
            const auto at = std::lower_bound(rows.begin(), rows.end(), planet, [](const auto& row, auto id) { return row.planet < id; });
            if (at != rows.end() && at->planet == planet) for (const auto& entry : at->queues[channel]) {
                queued = to_single(queued + numeric::from_fixed(entry.last_remaining)); busy = true;
                entered.insert(entry.build_id);
            }
        }
        // WGA-350: the end of the build frees the queue. A built unit that still waits for its group must not hold it: its task
        // is unfinished, its purchase is not. A purchase the world has not taken over yet counts with its whole build time.
        for (const auto& task : player.tasks) {
            if (task.source != 2 || !task.completion || task.associated_producer != planet || entered.contains(task.completion)) continue;
            const auto purchase = actions->purchases().find(task.completion);
            if (purchase == actions->purchases().end() || purchase->second.completed || purchase->second.failed
                || static_cast<std::size_t>(purchase->second.channel) != channel) continue;
            queued = to_single(queued + numeric::from_fixed(purchase->second.remaining)); busy = true;
        }
        for (auto* request : ordered([&](const Request& row) { return here(row) && task_of(row).request_until && task_of(row).request_planet == planet; })) {
            const auto* site = site_at(request->sites, planet);
            const Real funds = wait(*request);
            if (request->sites.forced) {
                if (site) { queued = to_single(queued + std::max(site->build_seconds, funds)); continue; }
                auto& task = task_of(*request); // WGA-521: no other planet may build it, so the purchase fails
                reset(task, false); task.request_order = 0; task.finished = task.failed = true;
                mark_galactic_tasks_changed();
                waiting.erase(request->index);
                signal_production_failed(player, task);
                continue;
            }
            if (!site || task_of(*request).request_until <= now || funds < queued) reset(task_of(*request), true);
            else queued = to_single(queued + std::max(site->build_seconds, funds));
        }
        // WGA-522: one waiting request that named this planet enters its queue per turn.
        const auto named = ordered([&](const Request& row) { return here(row) && !task_of(row).request_until && task_of(row).request_planet == planet; });
        if (!named.empty()) {
            auto& task = task_of(*named.front());
            const auto* site = site_at(named.front()->sites, planet);
            // A planet that lost the ability to build it returns it at its next turn; it starts nothing meanwhile.
            task.request_until = std::max(now + reservation, now + 1); task.request_order = ++order;
            if (site) queued = to_single(queued + std::max(site->build_seconds, wait(*named.front())));
        }
        // WGA-523: the bid for every request that is in no queue. The lowest score keeps the request.
        for (auto* request : ordered([&](const Request& row) { return here(row) && !row.sites.forced && !task_of(row).request_until; })) {
            auto& task = task_of(*request);
            const auto* site = site_at(request->sites, planet);
            if (!site || site->landing_full || wait(*request) < queued) {
                if (task.request_planet == planet) reset(task, false);
                continue;
            }
            Real score = to_single(to_single(to_single(queued + site->build_seconds) + site->travel_seconds) * site->level_factor);
            if (request->cost.raw() > 0 && site->price.raw() > 0)
                score = to_single(score * to_single(numeric::from_fixed(site->price) / numeric::from_fixed(request->cost)));
            if (!task.request_planet || score < task.request_score || task.request_planet == planet) {
                task.request_planet = planet; task.request_score = score;
            }
        }
        if (busy) continue;
        // WGA-524: a free queue starts the held purchase with the least time to spare, the first of equal ones.
        Request* chosen{}; Real least{};
        for (auto* request : ordered([&](const Request& row) { return here(row) && task_of(row).request_until && task_of(row).request_planet == planet; })) {
            const auto* site = site_at(request->sites, planet);
            if (!site) continue;
            const Real age = to_single(real(static_cast<std::int64_t>(now - std::min(now, request->proposal_frame))) / real(gc::galactic_frames_per_second));
            const Real spare = to_single(to_single(request->time_estimate - age) - site->build_seconds);
            if (!chosen || spare < least) { chosen = request; least = spare; }
        }
        if (!chosen) continue;
        auto& task = task_of(*chosen);
        const auto* running = plan(taskforce(task.taskforce)->plan);
        if (start_galactic_build(player, task, *running, planet)) {
            task.request_planet = 0; task.request_score = Real{}; task.request_until = task.request_order = 0;
            waiting.erase(chosen->index);
        } else reset(task, true); // the planet refused it after all: wait for another bid
    }
    return waiting;
}
} // namespace eawr::script::foc::ai
