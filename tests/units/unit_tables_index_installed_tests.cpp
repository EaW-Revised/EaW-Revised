// Installed-data name-index checks: every link and find() of a loaded table against the linear-scan reference, and one
// report line (counts, notes digest, content identity) that a build without the index prints identically. Arms: the default
// unit load of stock FoC or of the Remake chain, and the GC Start shape (the shared load of a prepared campaign's types).

#include "../support/env.hpp"
#include "unit_tables_support.hpp"
#include "unit_tables_index_reference.hpp"

#include "eawr/campaign/ai_selection_content.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/shared_unit_tables.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/units/galactic_types.hpp"
#include "eawr/sim/tactical/formation.hpp"
#include "eawr/units/script_type_names.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

#include <algorithm>
#include <chrono>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>
#include <set>
#include <span>
#include <tuple>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace unit_tables_test_support {
using namespace unit_tables_index_reference;
namespace {

struct Installed {
    std::vector<eawr::vfs::MountSpec> specs;
    eawr::data::Profile profile{eawr::data::Profile::foc};
};

// 0 = mounted; 77 = skip; 1 = failure.
int mount_installed(const bool mod, Installed& out) {
    const auto root = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) return 77;
    if (mod) {
        const auto mount = eawr::testing::remake_mount();
        if (!mount) { std::cout << "SKIP: Remake chain not configured\n"; return 77; }
        auto roots = eawr::vfs::mod_chain_roots(std::filesystem::path(mount->mod_root));
        for (const auto& [name, folder] : roots) {
            if (!std::filesystem::is_directory(folder)) { std::cout << "SKIP: Remake layer not installed: " << name << '\n'; return 77; }
        }
        roots.emplace_back("expansion", std::filesystem::path(*root) / "corruption" / "Data");
        roots.emplace_back("base", std::filesystem::path(*root) / "GameData" / "Data");
        auto chain = eawr::vfs::resolve_manifest_chain(roots);
        if (!chain) { std::cerr << eawr::core::format_diagnostic(chain.error()) << '\n'; return 1; }
        for (auto& layer : chain.value()) out.specs.push_back(std::move(layer.mount));
        out.profile = eawr::data::Profile::remake;
        return 0;
    }
    for (const auto& [id, folder] : {std::pair{std::string("expansion"), std::string("corruption")},
                                     std::pair{std::string("base"), std::string("GameData")}}) {
        auto manifest = eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data");
        if (!manifest) { std::cerr << eawr::core::format_diagnostic(manifest.error()) << '\n'; return 1; }
        out.specs.push_back(std::move(manifest).value().mount);
    }
    return 0;
}

} // namespace

// DEV-66: the reversal leg in open space. Compare the old full wheel and the
// current layout using the same installed profiles, search and fleet pacing.
// Independent double-precision measurement of each rotated box. Position
// and speed refer to the pivot, while projections use the hull centre.
struct ObservedHull {
    using Point = std::complex<double>;
    Point pivot{}, axis{1, 0}, half{}, offset{};
    void bind(eawr::sim::tactical::PassingHull hull) {
        const auto value = [](Fixed f) { return static_cast<double>(f.raw()) / Fixed::scale; };
        half = {value(hull.half.x), value(hull.half.y)};
        offset = {value(hull.centre.x), value(hull.centre.y)};
    }
    double gap(const ObservedHull& other) const {
        const auto delta = (pivot + axis * offset) - (other.pivot + other.axis * other.offset);
        const auto dot = [](Point a, Point b) { return std::abs((a * std::conj(b)).real()); };
        const auto side = [](Point h) { return Point{-h.imag(), h.real()}; };
        const auto extent = [&](const ObservedHull& s, Point h) {
            return s.half.real() * dot(s.axis, h) + s.half.imag() * dot(side(s.axis), h);
        };
        double result = 0;
        for (const auto h : {axis, side(axis), other.axis, side(other.axis)})
            result = std::max(result, dot(delta, h) - extent(*this, h) - extent(other, h));
        return result;
    }
};

static void measure_reversal(const eawr::sim::tactical::MotionTable& table, const std::vector<std::string>& names) {
    namespace t = eawr::sim::tactical;

    t::SpaceMovementRules rules;
    rules.formation_turns = true;
    if (!table.avoidance) { expect(false, "fleet requires avoidance rules"); return; }
    std::vector<t::FormationMember> ships(2 * names.size());
    std::vector<t::MotionProfile> limits(ships.size());
    std::vector<ObservedHull> hulls(ships.size());
    for (std::size_t i = 0; i < ships.size(); ++i) {
        const auto id = eawr::assets::object_type_crc(names[i / 2]);
        const auto* body = table.footprint(id);
        const auto* profile = table.find(id);
        expect(body && profile, "fleet has hulls and movement profiles");
        if (!body || !profile) return;
        limits[i] = *profile;
        limits[i].turning_floor = rules.minimum_turning_speed;
        auto& ship = ships[i];
        ship.entity = i + 1;
        ship.layer = body->layer;
        ship.hull = t::fleet_hull(table, *body);
        hulls[i].bind(t::passing_hull(table, *body));
        ship.occupation_radius = std::max(body->hull_sweep, std::max(ship.hull.x, ship.hull.y));
        if (i % 2 == 0) std::cout << names[i / 2] << " extents " << static_cast<double>(ship.hull.x.raw()) / Fixed::scale
            << ' ' << static_cast<double>(ship.hull.y.raw()) / Fixed::scale << " sweep " << static_cast<double>(body->hull_sweep.raw()) / Fixed::scale
            << " speed " << static_cast<double>(profile->max_speed.raw()) / Fixed::scale
            << " turn " << static_cast<double>(profile->rate_of_turn.raw()) / Fixed::scale << '\n';
        ship.position = point(raw(1300 + 425 * (2 * static_cast<int>(i / 2) + 1 - static_cast<int>(names.size()))), raw(i % 2 ? 530 : -530), 0);
    }
    const auto initial = t::fleet_layout(ships, point(raw(1300), 0, 0), {}, {}, rules);
    expect(initial && *initial == Fixed{}, "fleet begins facing east");
    if (!initial) return;
    using Point = std::complex<double>;
    const auto xy = [](Vec3 p) {
        return Point{static_cast<double>(p.x.raw()) / Fixed::scale, static_cast<double>(p.y.raw()) / Fixed::scale};
    };
    const auto crosses = [](const std::vector<Point>& a, const std::vector<Point>& b) {
        const auto side = [](Point p, Point q, Point r) { return (std::conj(q - p) * (r - p)).imag(); };
        for (std::size_t i = 1; i < a.size(); ++i) {
            const auto p = a[i - 1], q = a[i];
            for (std::size_t j = 1; j < b.size(); ++j) {
                const auto r = b[j - 1], s = b[j];
                if (std::max(p.real(), q.real()) < std::min(r.real(), s.real())
                    || std::max(r.real(), s.real()) < std::min(p.real(), q.real())
                    || std::max(p.imag(), q.imag()) < std::min(r.imag(), s.imag())
                    || std::max(r.imag(), s.imag()) < std::min(p.imag(), q.imag())) continue;
                if (side(p, q, r) * side(p, q, s) <= 0 && side(r, s, p) * side(r, s, q) <= 0) return true;
            }
        }
        return false;
    };
    const auto measure = [&](Vec3 goal, bool wheel, bool passing) {
        auto turned = ships;
        const auto heading = t::fleet_layout(turned, goal, initial, {}, rules);
        expect(heading.has_value(), "fleet retains the formation");
        if (!heading) return;
        std::vector<t::MotionState> paths(ships.size());
        Fixed finish{};
        for (std::size_t i = 0; i < ships.size(); ++i) {
            const auto& ship = (wheel ? ships : turned)[i];
            const auto target = t::fleet_destination(goal, ship.offset, *heading);
            auto route = t::plan_space_move(table, limits[i], *table.footprint(limits[i].type_id),
                t::CollisionWorld{90, {}, nullptr}, ship.entity, 0, ship.position, {}, {}, target);
            expect(route && !route.value().nodes.empty(), "reversal route found");
            if (!route || route.value().nodes.empty()) return;
            paths[i] = std::move(route).value();
            finish = std::max(finish, paths[i].nodes.back().frame);
        }
        for (std::size_t i = 0; i < ships.size(); ++i) t::pace_fleet_path(paths[i], limits[i], finish);
        if (passing || goal.y.raw()) {
            std::vector<t::FleetPass> group;
            for (std::size_t i = 0; i < ships.size(); ++i) {
                const auto& ship = turned[i];
                const auto* body = table.footprint(limits[i].type_id);
                const auto hull = t::passing_hull(table, *body);
                group.push_back({ship.entity, &paths[i], limits[i], ship.layer, ship.offset, hull.half,
                    body->hull_sweep, hull.centre});
            }
            if (passing) {
                // #13655 can move a reserved endpoint before pacing. The pass
                // must protect the adjusted route and preserve that exact slot.
                auto adjusted = paths;
                auto rerouted = group;
                for (std::size_t i = 0; i < adjusted.size(); ++i) rerouted[i].path = &adjusted[i];
                auto slot = adjusted.back().nodes.back().position;
                slot.y = Fixed::from_raw(slot.y.raw() + raw(30));
                adjusted.back().nodes.back().position = slot;
                const auto passed = t::fleet_pass(eawr::sim::InlineExecutor{}, rerouted, {}, {});
                expect(passed && passed.value() && adjusted.back().nodes.back().position == slot,
                    "a displaced final place is checked and retained during passing");
                const auto searched = paths;
                const auto alone = t::fleet_pass(eawr::sim::InlineExecutor{},
                    std::span<const t::FleetPass>{group}.first(2), {}, {});
                expect(alone && !alone.value() && paths == searched, "non-contacting ships retain every searched node");
                t::CollisionWorld blocked{90, {}, nullptr};
                blocked.map_bounds = t::MoveBounds{Fixed::from_raw(raw(-5000)), Fixed::from_raw(raw(-550)),
                    Fixed::from_raw(raw(5000)), Fixed::from_raw(raw(550))};
                const auto rejected = t::fleet_pass(eawr::sim::InlineExecutor{}, group, blocked, {});
                expect(rejected && !rejected.value() && paths == searched, "no room keeps every searched path intact");
            }
            t::FleetPassBudget budget;
            auto original = paths;
            const auto clear = t::fleet_pass(eawr::sim::InlineExecutor{}, group, {}, {}, &budget);
            if (passing) {
                expect(clear && clear.value(), "a clear reversal gets a passing route");
                // Reuse the internal check. A single world query must stop
                // inside its candidate list without publishing half a pass.
                auto repeated = group;
                std::vector<t::TrackedLeaf> crowd;
                for (std::size_t i = 0; i < repeated.size(); ++i) {
                    repeated[i].path = &original[i];
                    if (paths[i] == original[i]) continue;
                    const auto p = original[i].nodes.front().position;
                    for (int j = 0; j < 514; ++j) {
                        t::TrackedLeaf leaf;
                        leaf.entity = static_cast<eawr::sim::EntityId>(100 + crowd.size());
                        leaf.start = leaf.end = {p.x, p.y};
                        leaf.x_extent = leaf.y_extent = leaf.reach = Fixed::from_raw(raw(5));
                        leaf.facing.x = Fixed::from_raw(raw(1));
                        leaf.collision = t::collision_static;
                        crowd.push_back(leaf);
                    }
                }
                const auto before = original;
                t::CollisionWorld dense{90, {}, &crowd};
                budget.remaining = 600;
                const auto declined = t::fleet_pass(eawr::sim::InlineExecutor{}, repeated, dense, {}, &budget);
                expect(declined && !declined.value() && budget.remaining == 0 && original == before,
                    "world pairs exhaust the remaining allowance inside a single query");
            }
            else std::cout << (clear && clear.value() ? "passing " : "searched ");
        }
        if (passing) {
            t::TacticalReplay replay;
            replay.setup.players = {{1, 1, 1, t::player_flag_commandable}};
            replay.setup.space_fleet_grouping = true;
            replay.final_tick_count = table.avoidance->search_delay + 10;
            replay.commands.push_back({{0, 1, 0}, {}, t::MovePayload{goal}});
            for (std::size_t i = 0; i < ships.size(); ++i) {
                replay.setup.units.push_back({ships[i].entity, limits[i].type_id, 1, ships[i].position,
                    t::yaw_rotation(Fixed{}).value(), {}});
                replay.commands.back().units.push_back(ships[i].entity);
            }
            std::vector<t::MotionState> reference;
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                auto session = t::TacticalSession::from_replay(replay, {}, {}, table);
                expect(static_cast<bool>(session), "mixed fleet starts");
                if (!session) { std::cerr << session.error().message << '\n'; return; }
                const eawr::platform::ThreadWorkerAdapter executor(workers);
                for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) {
                    const auto step = session.value().step(executor);
                    if (!step) { expect(false, step.error().message); return; }
                    if (workers == 2 && (tick == 1 || tick == replay.final_tick_count - 2)) {
                        const auto saved = session.value().save_checkpoint_state();
                        expect(saved && session.value().load_checkpoint_state(saved.value()), "passing checkpoint resumes");
                    }
                }
                std::vector<t::MotionState> landed;
                for (const auto& ship : ships) {
                    auto motion = session.value().motion_state(ship.entity);
                    expect(motion && motion->nodes.size() >= 2, "fleet lands moving paths");
                    if (!motion || motion->nodes.size() < 2) return;
                    landed.push_back(std::move(*motion));
                }
                if (workers == 1) reference = landed;
                else expect(landed == reference, "all passing nodes agree across workers");
            }
            paths = std::move(reference);
        }
        std::vector<std::vector<Point>> tracks(ships.size()), axes(ships.size());
        double total = 0;
        unsigned stopped = 0, longest = 0;
        std::int64_t last = 0;
        std::cout << "DEV-66 " << (wheel ? "wheel" : passing ? "passing" : "mirror") << " arrival frames";
        for (std::size_t i = 0; i < ships.size(); ++i) {
            auto& path = paths[i];
            auto position = ships[i].position;
            tracks[i].push_back(xy(position));
            axes[i].emplace_back(1, 0);
            const auto arrival = path.nodes.back().frame.raw();
            last = std::max(last, arrival - path.nodes.front().frame.raw());
            unsigned standing = 0;
            std::cout << ' ' << static_cast<double>(arrival - path.nodes.front().frame.raw()) / Fixed::scale;
            for (auto tick = static_cast<std::int64_t>(path.start_tick) + 1; tick <= (arrival + Fixed::scale - 1) / Fixed::scale; ++tick) {
                const auto sample = t::sample_motion(path, static_cast<std::uint64_t>(tick), position, {});
                expect(static_cast<bool>(sample), "reversal samples every tick");
                if (!sample) return;
                if (position == sample.value().position && !sample.value().finished) longest = std::max(longest, ++standing);
                else standing = 0;
                if (position == sample.value().position && tracks[i].back() != tracks[i].front()
                    && !sample.value().finished) ++stopped;
                position = sample.value().position;
                const auto degrees = static_cast<double>(sample.value().yaw.raw()) / Fixed::scale;
                axes[i].push_back(sample.value().finished ? axes[i].back() : std::polar(1.0, degrees * std::numbers::pi / 180));
                total += std::abs(xy(position) - tracks[i].back());
                tracks[i].push_back(xy(position));
            }
        }
        int pairs = 0;
        auto moving = tracks;
        for (auto& track : moving) track.erase(std::unique(track.begin(), track.end()), track.end());
        for (std::size_t i = 0; i < moving.size(); i += 2)
            for (std::size_t j = 1; j < moving.size(); j += 2)
                if (crosses(moving[i], moving[j])) ++pairs;
        std::cout << " distance " << total << " opposite pairs crossing " << pairs << '/' << names.size() * names.size()
                  << " stopped ticks " << stopped << " longest stand " << longest << '\n';
        if (goal.y != Fixed{}) return;
        if (passing) {
            expect(pairs == 0 && stopped == 0, "pass without crossing the other side or stopping on the way");
            expect(longest == 0, "the pass needs no stationary pivot");
            expect(last * 4 <= finish.raw() * 5, "passing adds at most one quarter to the mirror time");
        }
        // Project both scaled model boxes onto all four hull axes at each tick.
        for (std::size_t i = 0; i < ships.size(); ++i) for (auto j = i + 1; j < ships.size(); ++j) {
            double closest = std::abs(tracks[i][0] - tracks[j][0]);
            double gap = closest;
            std::size_t overlap = 0;
            for (const auto n : {i, j}) {
                tracks[n].resize(std::max(tracks[i].size(), tracks[j].size()), tracks[n].back());
                axes[n].resize(tracks[n].size(), axes[n].back());
            }
            for (std::size_t k = 1; k < tracks[i].size(); ++k) {
                const auto delta = tracks[i][k] - tracks[j][k];
                closest = std::min(closest, std::abs(delta));
                for (const auto n : {i, j}) {
                    hulls[n].pivot = tracks[n][k];
                    hulls[n].axis = axes[n][k];
                }
                const auto separation = hulls[i].gap(hulls[j]);
                gap = std::min(gap, separation);
                if (separation == 0) ++overlap;
            }
            if (passing) expect(gap > 0, "projected fleet hulls remain apart");
            std::cout << "pair " << i + 1 << '/' << j + 1 << " closest " << closest
                      << " min separating gap " << gap << " box overlap ticks " << overlap << '\n';
        }
    };
    const auto west = point(raw(-1200), 0, 0);
    measure(west, true, false);
    measure(west, false, false);
    measure(west, false, true);
    if (names.size() != 3) return;
    for (const bool wide : {false, true}) {
        if (wide) {
            for (std::size_t i = 0; i < ships.size(); ++i)
                ships[i].position = point(raw(600 + 700 * static_cast<int>(i / 2)), raw(i % 2 ? 1500 : -1500), 0);
            const auto reset = t::fleet_layout(ships, point(raw(1300), 0, 0), {}, {}, rules);
            expect(reset && *reset == Fixed{}, "wide fleet begins facing east");
            if (!reset) return;
        }
        for (const auto& [angle, x, y] : {std::tuple{120, -1250, 2165}, std::tuple{135, -1768, 1768},
                std::tuple{136, -1798, 1737}}) {
            std::cout << (wide ? "wide " : "normal ") << angle << " degrees ";
            measure(point(raw(1300 + x), raw(y), 0), false, false);
        }
    }
}

// DEV-66 fleets of three ranks of two, each facing east and ordered along its
// own centre line. Measure every hull pair on every tick.
struct FleetOrder {
    std::uint64_t tick{};
    std::size_t fleet{};
    int x{};
    bool stop{};
};
struct FleetRun {
    unsigned between{}, internal{};
    double nearest{1e9};
    std::array<std::size_t, 2> bent{};
    // The second fleet's check saw a bent first-fleet ship in a place that the
    // paced paths, seen by the first fleet's own check, never predicted.
    bool sees_bend{};
};
static FleetRun fly_fleets(const eawr::sim::tactical::MotionTable& table, const std::vector<std::string>& names,
    const std::vector<std::pair<int, int>>& starts, const std::vector<FleetOrder>& orders, bool wheel,
    std::uint64_t ticks) {
    namespace t = eawr::sim::tactical;
    struct Probe final : t::PathSearchProbe {
        std::vector<t::TrackedLeaf> first, second;
        std::set<eawr::sim::EntityId> bent;
        std::uint64_t now() noexcept override { return 0; }
        void searched(const t::PathSearchStats&) noexcept override {}
        void fleet_passed(eawr::sim::EntityId id, Fixed, Fixed) noexcept override { bent.insert(id); }
        void fleet_checked(eawr::sim::EntityId id, const t::CollisionWorld& world, std::size_t, std::size_t) noexcept override {
            const bool other = id > 6;
            auto& out = other ? second : first;
            if (!out.empty()) return;
            // Leave out the second view's last window: the first view may end before it.
            for (const auto* layer : world.layers) if (layer)
                for (std::size_t k = 0; k + (other ? 1U : 0U) < layer->windows.size(); ++k)
                    for (const auto& leaf : layer->windows[k]) if (leaf.entity <= 6) out.push_back(leaf);
        }
        ~Probe() override { t::set_path_search_probe(nullptr); }
    };
    FleetRun run;
    t::TacticalReplay replay;
    replay.setup.players = {{1, 1, 1, t::player_flag_commandable}};
    replay.setup.space_fleet_grouping = true;
    replay.setup.legacy_fleet_wheel = wheel;
    replay.final_tick_count = ticks;
    std::vector<std::vector<eawr::sim::EntityId>> ids(starts.size());
    std::vector<ObservedHull> observed(6 * starts.size());
    for (std::size_t fleet = 0; fleet < starts.size(); ++fleet) {
        for (int i = 0; i < 6; ++i) {
            const auto id = static_cast<eawr::sim::EntityId>(replay.setup.units.size() + 1);
            const auto type = eawr::assets::object_type_crc(names[static_cast<std::size_t>(i / 2)]);
            observed[id - 1].bind(t::passing_hull(table, *table.footprint(type)));
            const auto start = point(raw(starts[fleet].first + 850 * (i / 2)),
                raw(starts[fleet].second + (i % 2 ? 530 : -530)), 0);
            replay.setup.units.push_back({id, type, 1, start, t::yaw_rotation(Fixed{}).value(), {}});
            replay.setup.units.back().garrison_enabled = false;
            ids[fleet].push_back(id);
        }
    }
    std::uint32_t sequence = 0;
    for (const auto& order : orders) {
        replay.commands.push_back({{order.tick, 1, sequence++}, ids[order.fleet], t::MovePayload{
            point(raw(order.x), raw(starts[order.fleet].second), 0)}});
        if (order.stop) replay.commands.back().payload = t::StopPayload{};
    }
    const eawr::sim::InlineExecutor executor;
    auto session = t::TacticalSession::from_replay(replay, {}, {}, table);
    if (!session) { expect(false, session.error().message); return run; }
    Probe probe;
    t::set_path_search_probe(&probe);
    const auto value = [](Fixed f) { return static_cast<double>(f.raw()) / Fixed::scale; };
    for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) {
        const auto step = session.value().step(executor);
        if (!step) { expect(false, step.error().message); return run; }
        for (std::size_t i = 0; i < observed.size(); ++i) {
            const auto unit = session.value().unit_state(static_cast<eawr::sim::EntityId>(i + 1));
            if (!unit) { expect(false, "a fleet lost a ship"); return run; }
            observed[i].pivot = {value(unit->position.x), value(unit->position.y)};
            observed[i].axis = std::polar(1.0, value(t::yaw_degrees(unit->rotation).value()) * std::numbers::pi / 180);
            for (std::size_t j = 0; j < i; ++j) {
                const auto gap = observed[i].gap(observed[j]);
                if (i / 6 == j / 6) {
                    if (!gap) ++run.internal;
                } else {
                    run.nearest = std::min(run.nearest, gap);
                    if (!gap) ++run.between;
                }
            }
        }
    }
    for (const auto id : probe.bent) ++run.bent[id > 6 ? 1 : 0];
    const auto distant = [&](const auto& a, const auto& b) {
        return std::hypot(value(a.x) - value(b.x), value(a.y) - value(b.y)) > 5;
    };
    run.sees_bend = std::any_of(probe.second.begin(), probe.second.end(), [&](const t::TrackedLeaf& leaf) {
        return probe.bent.contains(leaf.entity) && std::all_of(probe.first.begin(), probe.first.end(),
            [&](const t::TrackedLeaf& old) {
                return old.entity != leaf.entity || (distant(leaf.start, old.start) && distant(leaf.start, old.end));
            });
    });
    return run;
}

static void measure_fleets(const eawr::sim::tactical::MotionTable& table, const std::vector<std::string>& names, bool mod) {
    const std::uint64_t ticks = mod ? 5600 : 2400;
    const auto fly = [&](const std::string& label, const std::vector<std::pair<int, int>>& starts,
                         const std::vector<FleetOrder>& orders, bool wheel = false) {
        const auto run = fly_fleets(table, names, starts, orders, wheel, ticks);
        std::cout << "Fleets " << label << " between " << run.between << " internal " << run.internal << " gap "
                  << run.nearest << " bent " << run.bent[0] << ' ' << run.bent[1] << " sees bend " << run.sees_bend << '\n';
        return run;
    };
    for (const std::uint64_t gap : {0U, 1U, 30U}) {
        const auto run = fly("repeat " + std::to_string(gap), {{450, 0}}, {{0, 0, -1200, false}, {gap, 0, -1200, false}});
        expect(run.bent[0] && !run.internal, "a repeated order keeps the pass");
    }
    // Report only: another point behind, and a stop before the same order.
    fly("farther point 30", {{450, 0}}, {{0, 0, -1200, false}, {30, 0, -1700, false}});
    for (const std::uint64_t at : {1U, 30U})
        fly("stop " + std::to_string(at), {{450, 0}}, {{0, 0, -1200, false}, {at, 0, 0, true}, {at + 1, 0, -1200, false}});
    if (mod) return;
    const auto adjacent = [&](int separation, std::uint64_t later, bool wheel) {
        return fly("adjacent " + std::to_string(separation * 2) + (wheel ? " wheel " : " later ") + std::to_string(later),
            {{450, -separation}, {450, separation}}, {{0, 0, -1200, false}, {later, 1, -1200, false}}, wheel);
    };
    for (const bool wheel : {true, false})
        expect(!adjacent(1300, 0, wheel).between, "a passing bend must not cross into an adjacent fleet");
    expect(!adjacent(1300, 1, false).between, "nor when the neighbour was ordered earlier");
    // The first fleet has planned its bends before this neighbour has any order.
    constexpr unsigned later_limit = 126;
    expect(adjacent(1300, 60, false).between <= later_limit, "a neighbour ordered later overlaps no more than the measured limit");
    const auto apart = adjacent(3000, 0, false);
    expect(!apart.between && apart.bent[0] && apart.sees_bend,
        "the second fleet sees the first pass instead of the earlier paced paths");
    const auto behind = fly("behind", {{450, 0}, {5450, 2}}, {{0, 0, -1200, false}, {0, 1, 3800, false}});
    expect(behind.bent[0] && behind.bent[1] && !behind.between && !behind.internal,
        "a midline through the fleets' own layout separates nothing");
}

// Live session proof for the clip orders. Use the actual rotations, including
// the long broadside portion of the Remake Destroyer turn, at every tick.
static void measure_clip(const eawr::sim::tactical::MotionTable& table, const std::vector<std::string>& names, bool mod) {
    namespace t = eawr::sim::tactical;
    using Point = std::complex<double>;
    const auto value = [](Fixed f) { return static_cast<double>(f.raw()) / Fixed::scale; };
    const auto pos = [](int x, int y) { return point(raw(x), raw(y), 0); };
    const auto xy = [&](Vec3 p) { return Point{value(p.x), value(p.y)}; };
    struct Ship : ObservedHull {
        double yaw{}, top{}, rate{}, peak{}, spin{}, distance{}, bend_peak{}, bend_spin{};
        std::uint64_t last{}, stopped{};
        bool moving{};
    };
    struct Pair { double gap{1e9}; std::uint64_t closest{}, overlaps{}; };
    struct Probe final : t::PathSearchProbe {
        std::array<Fixed, 11> start{}, end{};
        std::size_t checks{};
        std::chrono::steady_clock::time_point started;
        double pass_ms{};
        void fleet_check_started() noexcept override { started = std::chrono::steady_clock::now(); }
        void fleet_checked(eawr::sim::EntityId, const t::CollisionWorld&, std::size_t n, std::size_t) noexcept override {
            checks = std::max(checks, n);
            pass_ms = std::max(pass_ms,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
        }
        std::uint64_t now() noexcept override { return 0; }
        void searched(const t::PathSearchStats&) noexcept override {}
        void fleet_passed(eawr::sim::EntityId id, Fixed from, Fixed to) noexcept override {
            if (id < start.size()) { start[id] = from; end[id] = to; }
        }
        ~Probe() override { t::set_path_search_probe(nullptr); }
    };
    for (const int scene : {0, 1, 2}) {
        const auto turn = scene == 1 ? 900U : mod ? 1731U : 1901U;
        std::uint64_t third = mod ? 7762U : 4172U;
        t::TacticalReplay replay;
        replay.setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 1, t::player_flag_commandable}};
        replay.setup.space_fleet_grouping = true;
        replay.final_tick_count = mod ? 13503 : 6393;
        std::array<Ship, 6> ships{};
        std::vector<eawr::sim::EntityId> ids;
        for (std::size_t i = 0; i < ships.size(); ++i) {
            const auto type = eawr::assets::object_type_crc(names[i / 2]);
            const auto* body = table.footprint(type);
            const auto* profile = table.find(type);
            if (!body || !profile) { expect(false, "clip ship needs a movement profile"); return; }
            ids.push_back(static_cast<eawr::sim::EntityId>((mod ? 5 : 4) + i));
            const auto start = pos(-1370 + 850 * static_cast<int>(i / 2), i % 2 ? 110 : -950);
            replay.setup.units.push_back({ids.back(), type, 1, start, t::yaw_rotation(Fixed{}).value(), {}});
            replay.setup.units.back().garrison_enabled = false;
            ships[i].bind(t::passing_hull(table, *body));
            ships[i].pivot = xy(start);
            if (!scene && !(i % 2)) {
                const auto old = t::fleet_hull(table, *body);
                std::cout << "Hull " << names[i / 2] << " half " << ships[i].half << " offset " << ships[i].offset
                    << " layout " << value(old.x) << ' ' << value(old.y) << '\n';
            }
            ships[i].top = value(profile->max_speed);
            ships[i].rate = value(profile->rate_of_turn);
        }
        // Independent draw bounds from the stock and Remake viewer
        // captures. The collidable mesh can extend beyond the drawn bow.
        std::array<ObservedHull, 6> visible{};
        const auto drawn = [](double bow, double stern, double left, double right) {
            ObservedHull result;
            result.half = {(bow + stern) / 2, (right - left) / 2};
            result.offset = {(bow - stern) / 2, (right + left) / 2};
            return result;
        };
        visible[0] = visible[1] = mod ? drawn(391.487, 378.252, -215.95, 215.95)
            : drawn(434.498, 208.049, -209.745, 209.932);
        visible[2] = visible[3] = mod ? drawn(186.447, 152.282, -89.724, 89.724)
            : drawn(110.5204, 167.36925, -78.90652, 78.906435);
        visible[4] = visible[5] = mod ? drawn(59.591, 58.797, -12.945, 12.965)
            : drawn(50.448, 51.160, -21.076, 21.076);
        std::array<double, 3> visible_gap{1e9, 1e9, 1e9};
        if (!mod && !scene) {
            // Viewer 251f60564e, entities 4 and 6. The bow first entered
            // the Acclamator on frame 4778. The pivots alone miss it.
            auto destroyer = visible[0], escort = visible[2];
            const Point a{-1663.073874, -472.500421}, b{-2053.942964, 26.525682};
            const Point da{-1.330491, 1.025765}, db{-0.428732, 1.757013};
            destroyer.axis = da / std::abs(da);
            escort.axis = db / std::abs(db);
            destroyer.pivot = a - da;
            escort.pivot = b - db;
            const auto prior = destroyer.gap(escort);
            destroyer.pivot = a;
            escort.pivot = b;
            std::cout << "Stock wheel frames 4777 4778 gaps " << prior << ' ' << destroyer.gap(escort) << '\n';
            expect(prior > 0 && destroyer.gap(escort) == 0, "detect the drawn bow contact at frame 4778");
            destroyer.bind(t::passing_hull(table, *table.footprint(eawr::assets::object_type_crc(names[0]))));
            escort.bind(t::passing_hull(table, *table.footprint(eawr::assets::object_type_crc(names[1]))));
            expect(destroyer.gap(escort) == 0, "the pass must also detect the 4778 contact with collision geometry");
        }
        replay.commands.push_back({{450, 1, 0}, ids, t::MovePayload{pos(780, -420)}});
        replay.commands.push_back({{turn, 1, 1}, ids, t::MovePayload{pos(-1720, -420)}});
        if (scene != 2) replay.commands.push_back({{third, 1, 2}, ids, t::MovePayload{pos(-1720, 830)}});
        std::array<std::array<Pair, 6>, 6> pairs{};
        std::array<double, 3> gaps{1e9, 1e9, 1e9};
        std::array<std::uint64_t, 3> overlaps{}, arrivals{};
        std::vector<std::string> hashes;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto session = t::TacticalSession::from_replay(replay, {}, {}, table);
            if (!session) { expect(false, session.error().message); return; }
            Probe probe;
            if (workers == 1) t::set_path_search_probe(&probe);
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) {
                if (scene == 2 && tick == third) {
                    const auto next = session.value().submit({{third, 1, 2}, ids, t::MovePayload{pos(780, -420)}});
                    if (!next) { expect(false, next.error().message); return; }
                }
                const auto step = session.value().step(executor);
                if (!step) { expect(false, step.error().message); return; }
                if (workers != 1) {
                    if (hashes[tick] != step.value().state_sha256) { expect(false, "clip hashes differ"); return; }
                    continue;
                }
                hashes.push_back(step.value().state_sha256);
                if (tick < 450) continue;
                const auto leg = tick < turn ? 0U : tick < third ? 1U : 2U;
                if (tick == turn) for (const auto& ship : ships)
                    expect((ship.last + 1 == tick) == (scene == 1), "confirm actual speed at the reversal order");
                if (tick == turn + 20 || tick == third + 20) {
                    std::uint64_t finish = 0;
                    for (auto id : ids) {
                        const auto route = session.value().motion_state(id);
                        if (!route || route->nodes.empty()) { expect(false, "every clip ship has a route"); return; }
                        const auto& node = route->nodes.back();
                        finish = std::max(finish, static_cast<std::uint64_t>(std::ceil(value(node.frame))));
                        std::cout << "CLIP route " << scene << " at " << tick << " ship " << id << " nodes "
                            << route->nodes.size() << " arrival " << value(node.frame) << " start speed "
                            << value(route->start_speed) << " yaw " << value(route->start_yaw) << " to " << value(node.yaw)
                            << " end " << xy(node.position) << '\n';
                    }
                    if (scene == 2 && tick == turn + 20) third = finish + 1;
                }
                std::cout << "XY " << scene << ' ' << tick;
                for (std::size_t i = 0; i < ships.size(); ++i) {
                    auto& ship = ships[i];
                    const auto unit = session.value().unit_state(ids[i]);
                    if (!unit) { expect(false, "lost a clip ship"); return; }
                    std::cout << ' ' << unit->position.x.raw() << ' ' << unit->position.y.raw();
                    const auto center = xy(unit->position);
                    const auto yaw = value(t::yaw_degrees(unit->rotation).value());
                    const auto speed = std::abs(center - ship.pivot);
                    const auto spin = std::abs(std::remainder(yaw - ship.yaw, 360.0));
                    const auto frame = static_cast<double>(tick + 1);
                    if (frame > value(probe.start[ids[i]]) && frame - 1 < value(probe.end[ids[i]])) {
                        ship.bend_peak = std::max(ship.bend_peak, speed);
                        ship.bend_spin = std::max(ship.bend_spin, spin);
                    }
                    ship.peak = std::max(ship.peak, speed);
                    ship.spin = std::max(ship.spin, spin);
                    ship.distance += speed;
                    if (speed > 0) {
                        if (ship.moving && ship.last + 1 < tick) ship.stopped += tick - ship.last - 1;
                        ship.last = arrivals[leg] = tick;
                        ship.moving = true;
                    }
                    if (tick == turn || tick == third) ship.moving = false;
                    ship.pivot = center;
                    ship.yaw = yaw;
                    ship.axis = std::polar(1.0, yaw * std::numbers::pi / 180);
                    visible[i].pivot = center;
                    visible[i].axis = ship.axis;
                    if (tick < turn && std::abs(center.imag() - (i % 2 ? 110 : -950)) > 1) {
                        expect(false, "first leg leaves its lane");
                        return;
                    }
                    for (std::size_t j = 0; j < i; ++j) {
                        const auto& other = ships[j];
                        const auto gap = ship.gap(other);
                        visible_gap[leg] = std::min(visible_gap[leg], visible[i].gap(visible[j]));
                        auto& pair = pairs[j][i];
                        if (gap < pair.gap) { pair.gap = gap; pair.closest = tick; }
                        gaps[leg] = std::min(gaps[leg], gap);
                        if (gap == 0) { ++pair.overlaps; ++overlaps[leg]; }
                    }
                }
                std::cout << '\n';
            }
            if (workers != 1) continue;
            std::cout << "Clip peak checks " << scene << " " << probe.checks << " pass ms " << probe.pass_ms << '\n';
            for (std::size_t k = 0; k < gaps.size(); ++k) {
                std::cout << "CLIP scene " << scene << " leg " << k << " arrival " << arrivals[k] << " gap "
                    << gaps[k] << " overlaps " << overlaps[k] << " orders 450 " << turn << " " << third << '\n';
                std::cout << "Visible gap " << scene << " leg " << k << ' ' << visible_gap[k] << '\n';
                expect(visible_gap[k] > 0, "the recorded model surfaces also stay clear");
                expect(gaps[k] > 0 && arrivals[k] > 0, "all three clip legs fly clear");
            }
            for (std::size_t i = 0; i < ships.size(); ++i) {
                const auto& ship = ships[i];
                std::cout << "CLIP ship " << scene << " " << ids[i] << " peak " << ship.peak << "/" << ship.top
                    << " turn " << ship.spin << "/" << ship.rate << " distance " << ship.distance
                    << " bend peak " << ship.bend_peak << " bend turn " << ship.bend_spin
                    << " stopped " << ship.stopped << " last " << ship.last << '\n';
                expect(ship.stopped == 0, "no stop inside a clip leg");
                expect(ship.bend_peak <= ship.top + 0.0001 && ship.bend_spin <= ship.rate + 0.0001,
                    "the passing manoeuvre respects speed and turn limits");
                for (std::size_t j = 0; j < i; ++j) {
                    const auto& pair = pairs[j][i];
                    std::cout << "CLIP pair " << scene << " " << ids[j] << "/" << ids[i] << " gap " << pair.gap
                        << " tick " << pair.closest << " overlaps " << pair.overlaps << '\n';
                }
            }
        }
    }
}

// DEV-66: two columns of three fly an about-face to the west and, later, one back. The
// second arm plays the same orders under recording value 6, which exchanges no places.
struct SwapLeg {
    std::uint64_t arrival{}, overlaps{};
    double distance{}, gap{1e9};
};
struct SwapRun {
    std::array<SwapLeg, 2> legs{};
    // Where each order sends each ship along the columns, relative to the clicked point.
    std::array<std::array<double, 6>, 2> along{};
    std::vector<std::int64_t> trace; // every live ship's position on every tick
    std::vector<eawr::sim::tactical::UnitState> turn; // the ships as the second order finds them
};
// The ship whose engines are destroyed (none below 0), and the tick of the first hit.
struct SwapDamage {
    int ship{-1};
    std::uint64_t tick{};
};

static SwapRun fly_swap(const eawr::sim::tactical::MotionTable& motion,
    const eawr::sim::tactical::DurabilityTable& durability, const std::array<std::string, 6>& names, SwapDamage damage,
    bool lose, std::uint64_t back, bool value_six, const std::array<std::array<int, 2>, 6>& starts,
    const std::vector<eawr::sim::tactical::UnitState>* from = nullptr) {
    namespace t = eawr::sim::tactical;
    SwapRun run;
    std::array<t::TypeId, 6> types{};
    for (std::size_t i = 0; i < types.size(); ++i) types[i] = eawr::assets::object_type_crc(names[i]);
    const auto value = [](Fixed f) { return static_cast<double>(f.raw()) / Fixed::scale; };
    t::TacticalReplay replay;
    replay.setup.players = {{1, 1, 1, t::player_flag_commandable}};
    replay.setup.space_fleet_grouping = true;
    replay.setup.legacy_fleet_places = value_six;
    // From a given position the fleet only flies the second order.
    replay.final_tick_count = from ? back : 2 * back;
    std::vector<eawr::sim::EntityId> ids;
    std::array<ObservedHull, 6> hulls{};
    for (std::size_t i = 0; i < types.size(); ++i) {
        const auto* body = motion.footprint(types[i]);
        if (!body) { expect(false, "swap ship hull missing"); return run; }
        hulls[i].bind(t::passing_hull(motion, *body));
        ids.push_back(static_cast<eawr::sim::EntityId>(i + 1));
        replay.setup.units.push_back({ids.back(), types[i], 1,
            from ? (*from)[i].position : point(raw(starts[i][0]), raw(starts[i][1]), 0),
            from ? (*from)[i].rotation : t::yaw_rotation(Fixed{}).value(), {}});
        replay.setup.units.back().garrison_enabled = false;
    }
    std::uint32_t sequence = 0;
    const auto order = [&](std::uint64_t tick, std::vector<eawr::sim::EntityId> units, auto payload) {
        replay.commands.push_back({{tick, 1, sequence++}, std::move(units), payload});
    };
    const auto lethal = Fixed::from_raw(raw(10000000));
    const auto hurt = [&] {
        if (damage.ship < 0) return true;
        const auto i = static_cast<std::size_t>(damage.ship);
        const auto* health = durability.find(types[i]);
        std::uint32_t engine = 0;
        while (health && engine < health->hardpoints.size() && health->hardpoints[engine].role != t::HardpointRole::engine)
            ++engine;
        if (!health || engine == health->hardpoints.size()) return false;
        // The first hit strips the shields, the second destroys the engines.
        for (const auto at : {damage.tick, damage.tick + 1}) order(at, {ids[i]}, t::DamagePayload{lethal, engine});
        return true;
    };
    if (damage.tick < 2 && !hurt()) { expect(false, "no engine hardpoint to damage"); return run; }
    order(2, ids, t::MovePayload{from ? point(0, 0, 0) : point(raw(-2400), 0, 0)});
    if (!from) order(32, ids, t::MovePayload{point(raw(-2400), 0, 0)});
    if (damage.tick >= 2 && !hurt()) { expect(false, "no engine hardpoint to damage"); return run; }
    auto survivors = ids;
    if (lose) {
        for (const auto at : {back - 2, back - 1}) order(at, {ids[1]}, t::DamagePayload{lethal, 0xffffffffU});
        survivors.erase(survivors.begin() + 1);
    }
    if (!from) order(back, survivors, t::MovePayload{point(0, 0, 0)});
    std::vector<std::string> hashes;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        if (value_six && workers != 1) break;
        auto session = t::TacticalSession::from_replay(replay, {}, durability, motion);
        if (!session) { expect(false, session.error().message); return run; }
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::array<std::complex<double>, 6> last{};
        for (std::size_t i = 0; i < last.size(); ++i)
            last[i] = {value(replay.setup.units[i].position.x), value(replay.setup.units[i].position.y)};
        for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) {
            const auto step = session.value().step(executor);
            if (!step) { expect(false, step.error().message); return run; }
            if (workers == 2 && (tick == 600 || tick == back)) {
                const auto saved = session.value().save_checkpoint_state();
                expect(saved && session.value().load_checkpoint_state(saved.value()), "an exchange resumes from a save");
            }
            if (workers != 1) {
                if (hashes[tick] != step.value().state_sha256) { expect(false, "swap hashes differ"); return run; }
                continue;
            }
            hashes.push_back(step.value().state_sha256);
            const std::size_t k = tick < back ? 0 : 1;
            if (tick == 40 || tick == back + 40) for (std::size_t i = 0; i < ids.size(); ++i) {
                if (k == 1 && lose && i == 1) continue;
                const auto path = session.value().motion_state(ids[i]);
                if (!path) { expect(false, "swap ship has no route"); return run; }
                run.along[k][i] = value(path->target.x) + (k ? 0 : 2400);
            }
            if (damage.ship >= 0 && tick == damage.tick + 10) {
                const auto i = static_cast<std::size_t>(damage.ship);
                const auto state = session.value().durability_state(ids[i]);
                expect(state && !t::engines_online(*durability.find(types[i]), *state), "the damaged ship lost its engines");
            }
            if (tick == back && lose) expect(!session.value().unit_state(ids[1]), "the lost ship is gone");
            auto& leg = run.legs[k];
            std::array<bool, 6> live{};
            for (std::size_t i = 0; i < ids.size(); ++i) {
                const auto unit = session.value().unit_state(ids[i]);
                if (!unit) continue;
                live[i] = true;
                if (tick + 1 == back) run.turn.push_back(*unit);
                run.trace.push_back(unit->position.x.raw());
                run.trace.push_back(unit->position.y.raw());
                const std::complex<double> now{value(unit->position.x), value(unit->position.y)};
                if (const auto moved = std::abs(now - last[i]); moved > 0) {
                    leg.distance += moved;
                    leg.arrival = tick - (k ? back : 0);
                }
                last[i] = now;
                hulls[i].pivot = now;
                hulls[i].axis = std::polar(1.0, value(t::yaw_degrees(unit->rotation).value()) * std::numbers::pi / 180);
                for (std::size_t j = 0; j < i; ++j) if (live[j]) {
                    const auto gap = hulls[i].gap(hulls[j]);
                    leg.gap = std::min(leg.gap, gap);
                    if (gap == 0) ++leg.overlaps;
                }
            }
        }
    }
    return run;
}

static void measure_swap(const eawr::sim::tactical::MotionTable& table,
    const eawr::sim::tactical::DurabilityTable& durability, const std::vector<std::string>& names, bool mod) {
    namespace t = eawr::sim::tactical;
    const auto& frigate = names[1];
    const auto& escort = names[2];
    // A ship without engines needs long legs; both arms must arrive inside each.
    const std::uint64_t back = mod ? 12000 : 6000;
    const auto six = [](const std::string& name) { return std::array<std::string, 6>{name, name, name, name, name, name}; };
    // Sign +1 moves a ship with the clicked point, -1 mirrors it across the point.
    using Signs = std::array<int, 6>;
    constexpr Signs moved{1, 1, 1, 1, 1, 1}, mirrored{-1, -1, -1, -1, -1, -1};
    struct Case {
        std::string label;
        std::array<std::string, 6> fleet;
        SwapDamage damage;
        bool lose{};
        Signs first{}, second{};
        bool compare{true}; // neither later nor more overlap than under value 6
        bool identical{};   // both about-faces refused: the same positions as under value 6
        bool alone{};       // the sixth ship flies in a column of its own
        std::uint64_t limit{}; // most overlap pair-ticks on the way back; 0: not limited
    };
    std::vector<Case> cases{
        {"equal", six(escort), {}, false, moved, moved, true, false, false, 0},
        {"lost ship", six(escort), {}, true, moved, moved, true, false, false, 0},
        {"two types in two columns", {escort, escort, escort, frigate, frigate, frigate}, {}, false, moved, moved,
            true, false, false, 0},
        {"mixed column", {escort, escort, escort, frigate, escort, frigate}, {}, false, mirrored, moved, true, true,
            false, 0},
    };
    const auto* health = durability.find(eawr::assets::object_type_crc(frigate));
    const bool engines = health && std::any_of(health->hardpoints.begin(), health->hardpoints.end(),
        [](const auto& hardpoint) { return hardpoint.role == t::HardpointRole::engine && hardpoint.destroyable; });
    expect(engines || mod, "the frigate has engines to lose");
    if (engines) {
        cases.push_back({"engines lost on the old front ship", six(frigate), {2, 0}, false, mirrored, moved,
            true, true, false, 0});
        cases.push_back({"engines lost on the old rear ship", six(frigate), {0, 0}, false, mirrored, moved,
            true, true, false, 0});
        cases.push_back({"engines lost on a ship alone in its column", six(frigate), {5, 0}, false, mirrored, moved,
            true, true, true, 0});
        // Lost during the first turn: it was ordered healthy, the second order sees the slow ship.
        cases.push_back({"engines lost mid-turn on the last ship", six(frigate), {2, 100}, false, moved, mirrored,
            false, false, false, mod ? 3652U : 3178U});
        cases.push_back({"engines lost mid-turn on the leading ship", six(frigate), {0, 100}, false, moved, mirrored,
            false, false, false, 0});
    } else std::cout << "SWAP no engine hardpoint on " << frigate << '\n';
    for (const auto& c : cases) {
        double half_length = 0, half_width = 0;
        for (const auto& name : c.fleet) {
            const auto* body = table.footprint(eawr::assets::object_type_crc(name));
            if (!body) { expect(false, "swap ship hull missing"); return; }
            const auto hull = t::fleet_hull(table, *body);
            half_length = std::max(half_length, static_cast<double>(hull.x.raw()) / Fixed::scale);
            half_width = std::max(half_width, static_cast<double>(hull.y.raw()) / Fixed::scale);
        }
        // Ships 1-3 and 4-6 are the two columns, rear to front.
        const int spacing = static_cast<int>(4 * half_length) + 60;
        const int lane = static_cast<int>(2 * half_width) + 60;
        std::array<std::array<int, 2>, 6> starts{};
        for (int i = 0; i < 6; ++i) starts[static_cast<std::size_t>(i)] = {(i % 3 - 1) * spacing, i < 3 ? -lane : lane};
        if (c.alone) starts[5] = {0, 3 * lane};
        const auto swapped = fly_swap(table, durability, c.fleet, c.damage, c.lose, back, false, starts);
        const auto kept = fly_swap(table, durability, c.fleet, c.damage, c.lose, back, true, starts);
        for (std::size_t k = 0; k < 2; ++k) {
            for (const auto* run : {&kept, &swapped}) {
                const auto& leg = run->legs[k];
                std::cout << "SWAP " << c.label << (run == &kept ? " without" : " with") << " leg " << k << " arrival "
                          << leg.arrival << " distance " << leg.distance << " overlap pair-ticks " << leg.overlaps
                          << " gap " << leg.gap << '\n';
            }
            const auto& with = swapped.legs[k];
            const auto& without = kept.legs[k];
            expect(with.arrival > 0 && with.arrival + 100 < back && without.arrival + 100 < back,
                "both fleets arrive inside the leg");
            if (c.compare) expect(with.arrival <= without.arrival && with.overlaps <= without.overlaps,
                "an exchange is never later and never overlaps more");
            // Under value 6 two about-faces mirror twice.
            // A ship alone in its column moves the fleet's centre and tilts the bearing; the trace below covers that case.
            for (std::size_t i = 0; i < 6 && !c.alone; ++i) {
                if (k == 1 && c.lose && i == 1) continue;
                const auto sign = k ? c.second[i] : c.first[i];
                expect(std::abs(swapped.along[k][i] - sign * starts[i][0]) < 8
                        && std::abs(kept.along[k][i] - (k ? 1 : -1) * starts[i][0]) < 8,
                    "the ships exchange as a whole group or not at all");
            }
        }
        if (c.identical) expect(!swapped.trace.empty() && swapped.trace == kept.trace,
            "a refused exchange flies exactly as under value 6");
        if (c.limit) {
            // The stated limit, and the same about-face under value 6 from the very same position.
            expect(swapped.legs[1].overlaps <= c.limit, "the stated limit does not grow");
            if (swapped.turn.size() != 6) { expect(false, "six ships reach the second order"); continue; }
            const auto same = fly_swap(table, durability, c.fleet, {c.damage.ship, 0}, false, back, true, starts,
                &swapped.turn);
            std::cout << "SWAP " << c.label << " value 6 from the same position arrival " << same.legs[0].arrival
                      << " distance " << same.legs[0].distance << " overlap pair-ticks " << same.legs[0].overlaps
                      << " gap " << same.legs[0].gap << '\n';
        }
    }
    if (mod) return;
    for (const std::uint64_t later : {0U, 1U}) {
        const auto run = fly_fleets(table, {escort, escort, escort}, {{450, -1300}, {450, 1300}},
            {{0, 0, -1200, false}, {later, 1, -1200, false}}, false, 2400);
        std::cout << "SWAP neighbours later " << later << " between " << run.between << " internal " << run.internal
                  << " gap " << run.nearest << '\n';
        expect(!run.between && !run.internal, "two neighbouring fleets of equal ships stay clear");
    }
}

int unit_fleet_reversal(const bool mod) {
    Installed installed;
    if (const int status = mount_installed(mod, installed)) return status;
    auto filesystem = eawr::vfs::Vfs::mount(installed.specs);
    if (!filesystem) { std::cerr << eawr::core::format_diagnostic(filesystem.error()) << '\n'; return 1; }
    auto catalog = eawr::data::load_catalog(filesystem.value(), installed.profile);
    if (!catalog) { std::cerr << eawr::core::format_diagnostic(catalog.error()) << '\n'; return 1; }
    eawr::scene::VfsAssetCache cache(filesystem.value());
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.filesystem = &filesystem.value();
    input.model = cache.access().model;
    // Remake's Tartan flies with the fighter planner, outside the tracked formation.
    input.types = {"Star_Destroyer", mod ? "Acclamator_E" : "Acclamator_Assault_Ship"};
    input.types.push_back(mod ? "Lancer" : "Tartan_Patrol_Cruiser");
    input.script_named_types = false;
    auto tables = eawr::units::load_unit_tables(input);
    if (!tables) { std::cerr << eawr::core::format_diagnostic(tables.error()) << '\n'; return 1; }
    const auto motion = eawr::units::motion_table(tables.value());
    if (!motion) { std::cerr << eawr::core::format_diagnostic(motion.error()) << '\n'; return 1; }
    measure_fleets(motion.value(), input.types, mod);
    const auto durability = eawr::units::durability_table(tables.value());
    if (!durability) { std::cerr << eawr::core::format_diagnostic(durability.error()) << '\n'; return 1; }
    measure_swap(motion.value(), durability.value(), input.types, mod);
    measure_clip(motion.value(), input.types, mod);
    if (mod) input.types.pop_back();
    measure_reversal(motion.value(), input.types);
    return failures == 0 ? 0 : 1;
}

int unit_name_index_installed(const bool mod) {
    Installed installed;
    if (const int status = mount_installed(mod, installed)) return status;
    auto filesystem = eawr::vfs::Vfs::mount(installed.specs);
    if (!filesystem) { std::cerr << eawr::core::format_diagnostic(filesystem.error()) << '\n'; return 1; }
    auto catalog = eawr::data::load_catalog(filesystem.value(), installed.profile);
    if (!catalog) { std::cerr << eawr::core::format_diagnostic(catalog.error()) << '\n'; return 1; }
    eawr::scene::VfsAssetCache cache(filesystem.value());
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.filesystem = &filesystem.value();
    input.model = cache.access().model;
    auto tables = eawr::units::load_unit_tables(input);
    if (!tables) { std::cerr << eawr::core::format_diagnostic(tables.error()) << '\n'; return 1; }
    expect(tables.value().units.size() > 12, "the installed load produced more than the pinned fleet");
    report_tables(tables.value(), mod ? "remake chain" : "stock");
    compare_decode_threads(input, mod ? "remake chain" : "stock");
    return failures == 0 ? 0 : 1;
}

// SSU-09 on installed data: the default (pinned) load with and without the script-named types. Reports how many types the
// scripts add, the scan and load wall time (report only, never asserted), and the process private-memory growth of
// holding the extra types; checks that the closure keeps its order and that two loads agree.
int unit_script_named_installed(const bool mod) {
    Installed installed;
    if (const int status = mount_installed(mod, installed)) return status;
    auto filesystem = eawr::vfs::Vfs::mount(installed.specs);
    if (!filesystem) { std::cerr << eawr::core::format_diagnostic(filesystem.error()) << '\n'; return 1; }
    auto catalog = eawr::data::load_catalog(filesystem.value(), installed.profile);
    if (!catalog) { std::cerr << eawr::core::format_diagnostic(catalog.error()) << '\n'; return 1; }
    eawr::scene::VfsAssetCache cache(filesystem.value());
    const auto private_bytes = []() -> long long {
#ifdef _WIN32
        PROCESS_MEMORY_COUNTERS_EX counters{};
        if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)))
            return static_cast<long long>(counters.PrivateUsage);
#endif
        return -1;
    };
    const auto load = [&](const bool scripts, double& ms, const eawr::units::ScriptTypeNames* scanned = nullptr) {
        eawr::units::LoadInput input;
        input.catalog = &catalog.value().catalog;
        input.filesystem = &filesystem.value();
        input.model = cache.access().model;
        input.script_named_types = scripts;
        input.scanned_script_names = scanned;
        const auto start = std::chrono::steady_clock::now();
        auto tables = eawr::units::load_unit_tables(input);
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        return tables;
    };
    double plain_ms{}, full_ms{}, again_ms{};
    auto plain = load(false, plain_ms); // also warms the model cache for the closure
    if (!plain) { std::cerr << eawr::core::format_diagnostic(plain.error()) << '\n'; return 1; }
    const auto memory_before = private_bytes();
    auto full = load(true, full_ms);
    if (!full) { std::cerr << eawr::core::format_diagnostic(full.error()) << '\n'; return 1; }
    const auto memory_after = private_bytes();
    auto again = load(true, again_ms);
    if (!again) { std::cerr << eawr::core::format_diagnostic(again.error()) << '\n'; return 1; }
    const auto scan_start = std::chrono::steady_clock::now();
    auto scan = eawr::units::script_type_names(filesystem.value());
    const auto scan_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - scan_start).count();
    if (!scan) { std::cerr << eawr::core::format_diagnostic(scan.error()) << '\n'; return 1; }
    // #9138: the same load with the candidate names left out, so the report shows what the candidates add.
    auto literal_only_scan = scan.value();
    literal_only_scan.candidates.clear();
    // Both arms are warm (the loads above), the order alternates each round, and the report is the median of five rounds.
    std::vector<double> literal_runs, candidate_runs;
    std::optional<eawr::units::UnitTables> literal_only;
    for (int round = 0; round < 5; ++round) {
        double literal_run{}, candidate_run{};
        for (const bool literal_first : {round % 2 == 0, round % 2 != 0}) {
            if (literal_first) {
                auto loaded = load(true, literal_run, &literal_only_scan);
                if (!loaded) { std::cerr << eawr::core::format_diagnostic(loaded.error()) << '\n'; return 1; }
                if (!literal_only) literal_only = std::move(loaded).value();
            } else {
                auto loaded = load(true, candidate_run, &scan.value());
                if (!loaded) { std::cerr << eawr::core::format_diagnostic(loaded.error()) << '\n'; return 1; }
            }
        }
        literal_runs.push_back(literal_run);
        candidate_runs.push_back(candidate_run);
    }
    const auto median = [](std::vector<double> runs) {
        std::sort(runs.begin(), runs.end());
        return runs[runs.size() / 2];
    };
    const double literal_ms = median(literal_runs), candidates_ms = median(candidate_runs);
    const auto& p = plain.value();
    const auto& f = full.value();
    expect(f.units.size() >= p.units.size() && std::equal(p.units.begin(), p.units.end(), f.units.begin(),
        [](const auto& a, const auto& b) { return a.id == b.id; }), "SSU-09: the installed closure keeps its order");
    expect(eawr::units::content_identity(f) == eawr::units::content_identity(again.value()),
        "SSU-09: two installed loads with script-named types agree");
    for (const auto& id : f.script_named) expect(p.find(id) == nullptr, "SSU-09: a lookup-only type was not in the closure");
    expect(f.units.size() >= (*literal_only).units.size(), "#9138: the candidates only add types");
    std::cout << "candidate names (#9138): types " << (*literal_only).units.size() << " -> " << f.units.size()
              << ", lookup-only " << (*literal_only).script_named.size() << " -> " << f.script_named.size()
              << ", projectiles " << (*literal_only).projectiles.size() << " -> " << f.projectiles.size() << ", load ms "
              << literal_ms << " (literal names only) vs " << candidates_ms << " (with candidates), median of 5 warm rounds, alternating order, same scan handed over\n";
    for (const auto& id : f.script_named)
        if (std::find((*literal_only).script_named.begin(), (*literal_only).script_named.end(), id) == (*literal_only).script_named.end())
            std::cout << "  candidate-added: " << id << '\n';
    for (const auto& note : f.notes)
        if (note.owner == "Data/Scripts" && note.field == "Find_Object_Type")
            std::cout << "note: " << note.value << " types; " << note.reason << '\n';
    std::cout << "script-named types " << (mod ? "remake chain" : "stock") << ": lua files " << scan.value().files
              << " (" << scan.value().bytes << " bytes, " << scan.value().compiled_files << " compiled), literal names "
              << scan.value().names.size() << ", literal calls " << scan.value().literal_calls << ", other calls "
              << scan.value().other_calls << ", candidate names " << scan.value().candidates.size() << " from "
              << scan.value().candidate_chunks << " chunks (#9138); closure units " << p.units.size() << ", with scripts " << f.units.size()
              << ", lookup-only " << f.script_named.size() << ", projectiles " << p.projectiles.size() << " -> "
              << f.projectiles.size() << "; scan ms " << scan_ms << ", load ms " << plain_ms << " (plain, cold) / "
              << full_ms << " (with scripts) / " << again_ms << " (again); private bytes growth "
              << (memory_before < 0 ? -1 : memory_after - memory_before) << '\n';
    for (const auto& id : f.script_named) std::cout << "  lookup-only: " << id << '\n';
    return failures == 0 ? 0 : 1;
}

int unit_ability_lists_installed(const bool mod) {
    Installed installed;
    if (const int status = mount_installed(mod, installed)) return status;
    auto filesystem = eawr::vfs::Vfs::mount(installed.specs);
    if (!filesystem) { std::cerr << eawr::core::format_diagnostic(filesystem.error()) << '\n'; return 1; }
    auto catalog = eawr::data::load_catalog(filesystem.value(), installed.profile);
    if (!catalog) { std::cerr << eawr::core::format_diagnostic(catalog.error()) << '\n'; return 1; }
    eawr::scene::VfsAssetCache cache(filesystem.value());
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.filesystem = &filesystem.value();
    input.model = cache.access().model;
    input.types = {"Y_Wing_Squadron_Container"};
    auto tables = eawr::units::load_unit_tables(input);
    if (!tables) { std::cerr << eawr::core::format_diagnostic(tables.error()) << '\n'; return 1; }
    const auto* unit = tables.value().find("Y_Wing_Squadron_Container");
    expect(unit != nullptr, "WABL-01: installed team container loads");
    if (!unit) return 1;
    if (mod) {
        expect(unit->production.combat_bonuses.size() == 1
            && unit->production.combat_bonuses.front().name == "Black_Squadron_Vader_Combat_Bonus",
            "WABL-02: Remake childless marked container preserves its inherited combat bonus");
    } else {
        expect(unit->abilities.size() == 1 && unit->abilities.front().type == "ION_CANNON_SHOT",
            "WABL-01: stock list dispatch retains the authored ion-shot button");
        expect(unit->special_abilities.size() == 1
            && unit->special_abilities.front().name == "Y_Wing_Container_Ion_Cannon_Shot",
            "WABL-02: stock variant list replaces the base handler list");
    }
    std::cout << "ability-list installed contract: " << (mod ? "remake" : "stock")
              << " buttons " << unit->abilities.size() << " handlers " << unit->special_abilities.size()
              << " combat bonuses " << unit->production.combat_bonuses.size() << '\n';
    return failures == 0 ? 0 : 1;
}

// GC Start shape: the unit-table load a prepared campaign shares between its preparation steps (the same types and LoadInput
// as the live game session), for the stock Sandbox campaign or the Remake chain.
int unit_name_index_gc_start(const bool mod) {
    namespace cp = eawr::campaign;
    namespace gc = eawr::sim::galactic;
    Installed installed;
    if (const int status = mount_installed(mod, installed)) return status;
    auto filesystem = eawr::vfs::Vfs::mount(installed.specs);
    if (!filesystem) { std::cerr << eawr::core::format_diagnostic(filesystem.error()) << '\n'; return 1; }
    auto loaded = eawr::data::load_catalog(filesystem.value(), installed.profile);
    if (!loaded) { std::cerr << eawr::core::format_diagnostic(loaded.error()) << '\n'; return 1; }
    auto data = eawr::data::galactic::load_galactic_data(filesystem.value(), loaded.value().catalog);
    if (!data) { std::cerr << eawr::core::format_diagnostic(data.error()) << '\n'; return 1; }
    const auto types = eawr::units::galactic_type_table(loaded.value().catalog);
    cp::CampaignSetupOptions options;
    options.seed = 42;
    for (const auto& faction : data.value().factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
        const bool human = faction.name == "Rebel";
        if (human) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false))
            options.seats.push_back({gc::SeatId{id}, id, human ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, human ? id : 0});
    }
    std::vector<std::string> names;
    for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    auto planned = cp::plan_live_campaign_setup(filesystem.value(), data.value(), types, "Sandbox_Equal_Footing_Empire",
        options, "Normal_Default");
    if (!planned) {
        std::cout << "SKIP: the Sandbox campaign does not plan on these layers: " << planned.error().message << '\n';
        return 77;
    }
    auto shared = cp::prepare_shared_unit_tables(filesystem.value(), loaded.value().catalog, planned.value());
    if (!shared) { std::cerr << eawr::core::format_diagnostic(shared.error()) << '\n'; return 1; }
    expect(shared.value()->tables().units.size() > 12, "the shared GC Start load holds the campaign's types");
    report_tables(shared.value()->tables(), mod ? "gc start remake chain" : "gc start stock");
    return failures == 0 ? 0 : 1;
}

} // namespace unit_tables_test_support
