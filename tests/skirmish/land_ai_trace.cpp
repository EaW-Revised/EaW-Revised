// The land AI trace: two stock AI players fight a land skirmish on one stock map, and the trace records what each AI did.
// Observation only; it pins no behaviour. Every land AI change re-runs it and compares the summaries.
// Usage: land_ai_trace OUT_DIR [--ticks=N] [--seed=N] [--workers=N] [--difficulty=easy|normal|hard] [--map=LOGICAL_TED_PATH]
//        [--pairs=A:B,C:D] [--check]
// Without --map the first stock two-player land map (path order) with two spawnable teams is used; without --pairs every
// pair of the first three lobby factions. --check fails when a session cannot start or step, or an AI never ran.
// Per pair, OUT_DIR/<A>_vs_<B>/ gets summary.txt (also printed), proposals.csv, proposal-traces.txt, plans.csv,
// script-errors.csv, commands.csv, minutes.csv; without --pairs, OUT_DIR/summary.txt joins them.
#include "eawr/skirmish/ai.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/skirmish/land_content.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/core/text.hpp"
#include "eawr/platform/live_ai.hpp"
#include "eawr/platform/live_scripts.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/tactical/ai_level.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/scene/scene.hpp"
#include "../support/env.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace {
using namespace eawr;
namespace foc = script::foc;
using namespace sim::tactical;
using Fixed = sim::math::Fixed;

template<class T> T take(core::Result<T> value) {
    if (!value) throw std::runtime_error(value.error().code + ": " + value.error().message);
    return std::move(value).value();
}

struct Options {
    std::filesystem::path out;
    std::uint64_t ticks{18000}; // ten game minutes at 30 frames a second
    std::uint64_t seed{3207};
    std::size_t workers{1};
    AiLevel difficulty{AiLevel::normal};
    std::string map;
    std::vector<std::pair<std::string, std::string>> pairs;
    bool check{};
};

std::uint64_t positive(std::string_view text) {
    std::uint64_t value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || value == 0)
        throw std::runtime_error("expected a positive integer: " + std::string(text));
    return value;
}

Options parse(int argc, char** argv) {
    if (argc < 2) throw std::runtime_error("usage: land_ai_trace OUT_DIR [--ticks=N] [--seed=N] [--workers=N] "
                                           "[--difficulty=easy|normal|hard] [--map=PATH] [--pairs=A:B,...] [--check]");
    Options options;
    options.out = argv[1];
    for (int index = 2; index < argc; ++index) {
        const std::string_view arg(argv[index]);
        const auto value = [&](std::string_view key) -> std::optional<std::string_view> {
            if (!arg.starts_with(key)) return std::nullopt;
            return arg.substr(key.size());
        };
        if (arg == "--check") options.check = true;
        else if (const auto v = value("--ticks=")) options.ticks = positive(*v);
        else if (const auto v = value("--seed=")) options.seed = positive(*v);
        else if (const auto v = value("--workers=")) options.workers = static_cast<std::size_t>(positive(*v));
        else if (const auto v = value("--map=")) options.map = std::string(*v);
        else if (const auto v = value("--difficulty=")) {
            if (core::iequals(*v, "easy")) options.difficulty = AiLevel::easy;
            else if (core::iequals(*v, "hard")) options.difficulty = AiLevel::hard;
            else if (core::iequals(*v, "normal")) options.difficulty = AiLevel::normal;
            else throw std::runtime_error("unknown difficulty: " + std::string(*v));
        } else if (const auto v = value("--pairs=")) {
            std::stringstream list{std::string(*v)};
            for (std::string pair; std::getline(list, pair, ',');) {
                const auto colon = pair.find(':');
                if (colon == std::string::npos) throw std::runtime_error("a pair is FACTION:FACTION: " + pair);
                options.pairs.emplace_back(pair.substr(0, colon), pair.substr(colon + 1));
            }
        } else throw std::runtime_error("unknown argument: " + std::string(arg));
    }
    return options;
}

double credits(Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); }
double planar(const sim::math::Vec3& a, const sim::math::Vec3& b) {
    const auto scale = static_cast<double>(Fixed::scale);
    const double dx = static_cast<double>(a.x.raw() - b.x.raw()) / scale, dy = static_cast<double>(a.y.raw() - b.y.raw()) / scale;
    return std::sqrt(dx * dx + dy * dy);
}
std::string csv_quoted(std::string_view value) {
    std::string out = "\"";
    for (const auto ch : value) { if (ch == '"') out += '"'; out += ch; }
    return out + '"';
}
std::string first_line(std::string_view text) { return std::string(text.substr(0, text.find('\n'))); }
std::string tick_text(std::uint64_t tick) {
    if (tick == 0) return "never";
    std::ostringstream out;
    out << tick << " (" << std::fixed << std::setprecision(1) << static_cast<double>(tick) / logical_frames_per_second << " s)";
    return out.str();
}

struct Prepared {
    skirmish::Fixture fixture;
    units::UnitTables tables;
    skirmish::LandStartInputs inputs;
    skirmish::LandStart land;
};

// What one AI player did, folded over the run.
struct PlayerTrace {
    PlayerId id{};
    std::string faction;
    // First ticks (0 = never).
    std::uint64_t first_goal_proposed{}, first_goal_selected{}, first_plan_started{}, first_script_order{},
        first_accepted_order{}, first_unit_moved{}, first_shot_any{}, first_shot_enemy{}, first_enemy_killed{},
        first_capture{}, first_construction_started{}, first_construction_completed{}, first_purchase{},
        first_reinforcement{}, first_unit_lost{};
    std::map<std::string, std::uint64_t> plans_started, plans_finished, plans_failed;
    std::map<std::string, std::uint64_t> verbs;          // script commands issued, by verb
    std::map<std::string, std::uint64_t> verbs_dropped;  // script commands dropped before the world, by verb
    std::map<std::string, std::uint64_t> orders_accepted, orders_rejected; // by order kind
    std::uint64_t script_errors{}, thread_failures{}, shots{}, enemy_kills{}, losses{}, captures{}, constructions{},
        purchases{}, reinforcements{}, productions{};
    std::size_t units_start{}, units_end{}, moved_now{}, moved_ever{};
    double max_displacement{};
    double credits_start{}, credits_end{}, credits_min{}, spend_quoted{};
    std::set<std::string> object_targets, other_targets; // distinct proposal targets
};

struct Pair {
    std::string label;
    std::vector<PlayerTrace> players;
    std::uint64_t ticks{}, decided{};
    std::string map, map_sha256;
    std::uint64_t journal_plans_dropped{}, definition_notes{};
    std::vector<std::string> notes;
};

class Tracer {
public:
    Tracer(const Options& options, const vfs::Vfs& files, const data::Catalog& catalog, scene::VfsAssetCache& cache)
        : options_(options), files_(files), catalog_(catalog), cache_(cache) {}

    std::unique_ptr<Prepared> prepare(const std::string& map, const std::string& a, const std::string& b) {
        auto prepared = std::make_unique<Prepared>();
        auto& fixture = prepared->fixture;
        fixture.map = map;
        fixture.seed = options_.seed;
        skirmish::LobbySlot first{1, a, 0, false, {}};
        skirmish::LobbySlot second{2, b, 1, false, {}};
        first.difficulty = second.difficulty = options_.difficulty;
        fixture.slots = {first, second};
        units::UnitTables empty;
        const auto discovered = take(skirmish::read_land_start_inputs(fixture, files_, catalog_, empty));
        fixture.map_sha256 = discovered.common.map_sha256;
        fixture.match = discovered.common.match_defaults;
        units::LoadInput load;
        load.domain = BattleDomain::land; load.catalog = &catalog_;
        load.filesystem = &files_; const auto access = cache_.access(); load.model = access.model;
        std::set<std::string> requested;
        for (const auto& slot : fixture.slots) {
            const auto faction = std::find_if(discovered.factions.begin(), discovered.factions.end(),
                [&](const auto& row) { return row.faction == slot.faction; });
            if (faction != discovered.factions.end()) requested.insert(faction->forces.begin(), faction->forces.end());
        }
        if (requested.empty()) return nullptr;
        load.types.assign(requested.begin(), requested.end());
        prepared->tables = take(units::load_unit_tables(load));
        for (const auto& company : prepared->tables.land_companies)
            for (const auto& member : company.members) requested.insert(member.type);
        load.types.assign(requested.begin(), requested.end());
        prepared->tables = take(units::load_unit_tables(load));
        prepared->inputs = take(skirmish::read_land_start_inputs(fixture, files_, catalog_, prepared->tables));
        const auto gates = take(skirmish::authored_land_content_inputs(prepared->tables));
        prepared->land = take(skirmish::build_land_start(fixture, prepared->inputs, gates));
        return prepared;
    }

    Pair run(const Prepared& start, const std::string& a, const std::string& b) {
        Pair pair;
        pair.label = a + "_vs_" + b;
        pair.map = start.fixture.map;
        pair.map_sha256 = start.fixture.map_sha256;
        const auto folder = options_.out / pair.label;
        std::filesystem::create_directories(folder);
        names_.clear();
        for (const auto* tables : {&start.tables, &start.inputs.pad_tables}) {
            for (const auto& row : tables->units) names_.emplace(skirmish::type_id(row.id), row.id);
            for (const auto& row : tables->land_companies) names_.emplace(skirmish::type_id(row.id), row.id);
        }
        auto journal = std::make_shared<foc::AiJournal>();
        auto ai = take(platform::live_land_ai(start.land, start.inputs, start.tables, files_, {}, journal, true));
        for (const auto& note : ai.load_notes) pair.notes.push_back("load note: " + note.code + " " + note.message);
        auto world = take(TacticalSession::create(start.land.start.setup, start.land.content));
        auto session = take(ai.scripts->wrap(std::move(world)));

        std::map<PlayerId, std::size_t> index;
        for (const auto id : ai.players) {
            index[id] = pair.players.size();
            PlayerTrace trace;
            trace.id = id;
            trace.faction = id == 1 ? a : id == 2 ? b : "?";
            pair.players.push_back(trace);
        }
        const auto trace_of = [&](PlayerId id) -> PlayerTrace* {
            const auto found = index.find(id);
            return found == index.end() ? nullptr : &pair.players[found->second];
        };
        const auto note_first = [](std::uint64_t& slot, std::uint64_t tick) { if (slot == 0) slot = std::max<std::uint64_t>(tick, 1); };

        std::map<sim::EntityId, std::pair<PlayerId, TypeId>> identities;
        std::map<sim::EntityId, sim::math::Vec3> spawn;
        std::set<sim::EntityId> moved;
        std::set<std::tuple<std::uint64_t, PlayerId, std::uint64_t>> accepted;
        std::map<std::uint64_t, std::pair<PlayerId, std::string>> instances; // script instance -> AI player, plan
        for (const auto id : ai.players) instances[foc::freestore_instance(id)] = {id, "freestore"};

        std::ofstream plans(folder / "plans.csv"), errors(folder / "script-errors.csv"), minutes(folder / "minutes.csv");
        plans << "tick,player,plan,goal,target,event,detail\n";
        errors << "tick,player,instance,plan,code,script,line,message\n";
        minutes << "tick,minute,player,credits,units,units_moved_from_spawn,max_displacement,shots,enemy_kills,losses,"
                   "captures,constructions,purchases,reinforcements,plans_running\n";
        std::map<std::string, std::uint64_t> error_rows; // (player, code, script:line, message) -> count, printed once each
        std::map<PlayerId, std::int64_t> running;

        const auto sample_units = [&](std::uint64_t tick) {
            for (auto& trace : pair.players) { trace.moved_now = 0; trace.units_end = 0; }
            for (const auto& unit : session.world().units()) {
                auto* trace = trace_of(unit.owner);
                if (!trace) continue;
                ++trace->units_end;
                const auto [origin, inserted] = spawn.try_emplace(unit.entity_id, unit.position);
                if (inserted && tick == 0) ++trace->units_start;
                const double distance = planar(origin->second, unit.position);
                trace->max_displacement = std::max(trace->max_displacement, distance);
                if (distance > 20.0) {
                    ++trace->moved_now;
                    if (moved.insert(unit.entity_id).second) ++trace->moved_ever;
                    note_first(trace->first_unit_moved, tick);
                }
            }
        };
        const auto sample_minute = [&](std::uint64_t tick) {
            for (const auto& ledger : session.world().ledgers()) {
                auto* trace = trace_of(ledger.player);
                if (!trace) continue;
                const double wallet = credits(ledger.credits);
                if (tick == 0) { trace->credits_start = wallet; trace->credits_min = wallet; }
                trace->credits_end = wallet;
                trace->credits_min = std::min(trace->credits_min, wallet);
                minutes << tick << ',' << static_cast<double>(tick) / (60.0 * logical_frames_per_second) << ',' << trace->id << ','
                        << wallet << ',' << trace->units_end << ',' << trace->moved_now << ',' << trace->max_displacement << ','
                        << trace->shots << ',' << trace->enemy_kills << ',' << trace->losses << ',' << trace->captures << ','
                        << trace->constructions << ',' << trace->purchases << ',' << trace->reinforcements << ','
                        << running[trace->id] << '\n';
            }
        };
        sample_units(0);
        sample_minute(0);

        const platform::ThreadWorkerAdapter executor(options_.workers);
        for (std::uint64_t tick = 1; tick <= options_.ticks; ++tick) {
            auto stepped = session.step(executor);
            if (!stepped) {
                pair.notes.push_back("step " + std::to_string(tick) + " failed: " + stepped.error().code + " " + stepped.error().message);
                break;
            }
            const auto& result = stepped.value();
            pair.ticks = tick;
            // The AI journal: plan rows, consumed and cleared every tick so nothing is evicted.
            for (const auto& row : journal->plans) {
                if (row.event == "definition_diagnostic") { ++pair.definition_notes; pair.notes.push_back("definition: " + row.detail); continue; }
                PlayerId player = row.player;
                if (row.target.starts_with("INSTANCE_")) {
                    const auto id = positive(std::string_view(row.target).substr(9));
                    if (player != 0) instances[id] = {player, row.plan};
                    else if (const auto found = instances.find(id); found != instances.end()) player = found->second.first;
                }
                plans << row.tick << ',' << player << ',' << row.plan << ',' << row.goal << ',' << row.target << ',' << row.event
                      << ',' << csv_quoted(first_line(row.detail)) << '\n';
                auto* trace = trace_of(player);
                if (!trace) continue;
                if (row.event == "started") { ++trace->plans_started[row.plan]; ++running[player]; note_first(trace->first_plan_started, row.tick); }
                if (row.event == "finished" || row.event == "abandoned") { ++trace->plans_finished[row.plan + ":" + first_line(row.detail)]; --running[player]; }
                if (row.event == "failed") ++trace->plans_failed[first_line(row.detail).substr(0, 160)];
            }
            pair.journal_plans_dropped += journal->plans_dropped;
            journal->plans.clear();
            journal->plans_dropped = 0;
            journal->costs.clear();
            journal->services.clear();

            for (const auto& diagnostic : result.scripts.diagnostics) {
                const auto found = instances.find(diagnostic.instance);
                const PlayerId player = found != instances.end() ? found->second.first : 0;
                const std::string plan = found != instances.end() ? found->second.second : std::string{};
                if (auto* trace = trace_of(player)) ++trace->script_errors;
                const std::string key = std::to_string(player) + '|' + diagnostic.code + '|' + diagnostic.script + ':'
                    + std::to_string(diagnostic.line) + '|' + first_line(diagnostic.message);
                if (error_rows[key]++ == 0)
                    errors << diagnostic.tick << ',' << player << ',' << diagnostic.instance << ',' << plan << ',' << diagnostic.code
                           << ',' << diagnostic.script << ',' << diagnostic.line << ',' << csv_quoted(first_line(diagnostic.message)) << '\n';
            }
            for (const auto instance : result.scripts.thread_failures) {
                const auto found = instances.find(instance);
                if (found != instances.end()) if (auto* trace = trace_of(found->second.first)) ++trace->thread_failures;
            }
            for (const auto& routed : result.script_input) {
                PlayerId player = routed.submitted ? routed.key.player_id : 0;
                if (!routed.submitted) {
                    const auto found = instances.find(routed.command.issuer);
                    if (found != instances.end()) player = found->second.first;
                }
                auto* trace = trace_of(player);
                if (!trace) continue;
                ++trace->verbs[routed.command.verb];
                note_first(trace->first_script_order, tick);
                if (!routed.submitted) ++trace->verbs_dropped[routed.command.verb + ": " + first_line(routed.dropped.message).substr(0, 120)];
            }
            const auto& snapshot = *result.world.snapshot;
            for (const auto& unit : snapshot.instances()) identities[unit.entity_id] = {unit.owner, unit.type_id};
            const auto owner_of = [&](sim::EntityId id) -> PlayerId {
                const auto found = identities.find(id);
                return found == identities.end() ? 0 : found->second.first;
            };
            for (const auto& event : snapshot.events()) {
                auto* trace = trace_of(event.player);
                switch (event.kind) {
                case EventKind::order_accepted:
                    accepted.emplace(event.tick, event.player, event.sequence);
                    if (trace) {
                        ++trace->orders_accepted[std::string(to_string(event.order))];
                        if (event.order == OrderKind::move || event.order == OrderKind::attack || event.order == OrderKind::attack_move
                            || event.order == OrderKind::guard || event.order == OrderKind::land_garrison)
                            note_first(trace->first_accepted_order, event.tick);
                        if (event.order == OrderKind::buy || event.order == OrderKind::reinforce || event.order == OrderKind::pad_build) {
                            ++trace->purchases;
                            note_first(trace->first_purchase, event.tick);
                        }
                    }
                    break;
                case EventKind::order_rejected:
                    if (trace) ++trace->orders_rejected[std::string(to_string(event.order)) + ":" + std::string(to_string(event.reason))];
                    break;
                case EventKind::pad_captured:
                case EventKind::object_owner_changed:
                    if (trace) { ++trace->captures; note_first(trace->first_capture, event.tick); }
                    break;
                case EventKind::pad_construction_started:
                    if (trace) { ++trace->constructions; note_first(trace->first_construction_started, event.tick); }
                    break;
                case EventKind::pad_construction_completed:
                    if (trace) note_first(trace->first_construction_completed, event.tick);
                    break;
                case EventKind::reinforcement_unloaded:
                    if (trace) { ++trace->reinforcements; note_first(trace->first_reinforcement, event.tick); }
                    break;
                case EventKind::unit_destroyed: {
                    const auto owner = owner_of(event.unit);
                    if (auto* victim = trace_of(owner)) { ++victim->losses; note_first(victim->first_unit_lost, event.tick); }
                    break;
                }
                default: break;
                }
            }
            for (const auto& production : snapshot.productions())
                if (auto* trace = trace_of(production.owner)) ++trace->productions;
            for (const auto& event : snapshot.combat_events()) {
                if (event.kind == CombatEventKind::weapon_fired) {
                    const auto shooter = owner_of(event.shooter), target = owner_of(event.target);
                    auto* trace = trace_of(shooter);
                    if (!trace || target == shooter) continue;
                    ++trace->shots;
                    note_first(trace->first_shot_any, event.tick);
                    if (trace_of(target)) note_first(trace->first_shot_enemy, event.tick);
                }
            }
            // Kills of the other AI's units, credited to the shooter's side: the victim's opponent.
            for (const auto& event : snapshot.events()) {
                if (event.kind != EventKind::unit_destroyed) continue;
                const auto owner = owner_of(event.unit);
                if (!trace_of(owner)) continue;
                for (auto& other : pair.players)
                    if (other.id != owner) { ++other.enemy_kills; note_first(other.first_enemy_killed, event.tick); }
            }
            if (tick % 30 == 0) sample_units(tick);
            if (tick % 1800 == 0 || tick == options_.ticks) sample_minute(tick);
            if (session.world().outcome()) { pair.decided = session.world().outcome()->decided_tick; break; }
        }
        sample_units(pair.ticks);

        // Proposals: one row per (player, goal, event, reason).
        std::ofstream proposals(folder / "proposals.csv"), traces(folder / "proposal-traces.txt");
        proposals << "player,goal,event,reason,count,first_tick,last_tick,targets\n";
        for (const auto& entry : journal->proposals) {
            const auto& row = entry.second;
            std::string targets;
            for (const auto& target : row.targets) targets += (targets.empty() ? "" : " ") + target;
            proposals << row.player << ',' << row.goal << ',' << row.event << ',' << csv_quoted(row.reason) << ',' << row.count << ','
                      << row.first_tick << ',' << row.last_tick << ',' << csv_quoted(targets) << '\n';
            traces << "== player " << row.player << ' ' << row.goal << ' ' << row.event << ": " << row.reason << " (x" << row.count
                   << ", ticks " << row.first_tick << ".." << row.last_tick << ")\n"
                   << row.example_detail.substr(0, 4000) << "\n\n";
            auto* trace = trace_of(row.player);
            if (!trace) continue;
            for (const auto& target : row.targets)
                (target.starts_with("OBJECT_") ? trace->object_targets : trace->other_targets).insert(target);
            if (row.event == "proposed" || row.event == "selected") note_first(trace->first_goal_proposed, row.first_tick);
            if (row.event == "selected") note_first(trace->first_goal_selected, row.first_tick);
        }

        // Accepted spending, priced from the authored menus.
        const auto& economy = start.land.content.economy;
        std::ofstream commands(folder / "commands.csv");
        commands << "tick,player,sequence,kind,accepted,type\n";
        const auto record = session.record();
        for (const auto& command : record.commands) {
            auto* trace = trace_of(command.key.player_id);
            if (!trace) continue;
            const bool ok = accepted.contains({command.key.tick, command.key.player_id, command.key.sequence});
            TypeId type{};
            if (const auto* buy = std::get_if<BuyPayload>(&command.payload)) type = buy->type;
            else if (const auto* pad = std::get_if<PadBuildPayload>(&command.payload)) type = pad->type;
            commands << command.key.tick << ',' << command.key.player_id << ',' << command.key.sequence << ','
                     << to_string(order_kind(command.payload)) << ',' << (ok ? 1 : 0) << ',' << (type ? name(type) : "") << '\n';
            if (!ok || type == 0) continue;
            for (const auto& menu : economy.menus)
                if (const auto* option = menu.find(type)) { trace->spend_quoted += credits(option->price); break; }
        }

        std::ostringstream summary;
        write_summary(summary, pair);
        std::ofstream(folder / "summary.txt") << summary.str();
        std::cout << summary.str() << std::flush;
        if (!plans || !errors || !minutes || !proposals || !traces || !commands) throw std::runtime_error("could not write the trace outputs");
        return pair;
    }

private:
    std::string name(TypeId type) const {
        const auto found = names_.find(type);
        return found == names_.end() ? std::to_string(type) : found->second;
    }

    static void counts(std::ostream& out, const char* label, const std::map<std::string, std::uint64_t>& rows, std::size_t limit = 12) {
        std::vector<std::pair<std::string, std::uint64_t>> sorted(rows.begin(), rows.end());
        std::stable_sort(sorted.begin(), sorted.end(), [](const auto& x, const auto& y) { return x.second > y.second; });
        out << "  " << label << " (" << rows.size() << "):";
        if (sorted.empty()) out << " none";
        for (std::size_t i = 0; i < sorted.size() && i < limit; ++i) out << (i ? ", " : " ") << sorted[i].first << " x" << sorted[i].second;
        if (sorted.size() > limit) out << ", ...";
        out << '\n';
    }

    void write_summary(std::ostream& out, const Pair& pair) const {
        out << "=== " << pair.label << " on " << pair.map << " (sha256 " << pair.map_sha256.substr(0, 12) << "), seed " << options_.seed
            << ", difficulty " << to_string(options_.difficulty) << ", ticks run " << pair.ticks << " of " << options_.ticks;
        if (pair.decided) out << ", decided at " << pair.decided;
        out << "\n";
        if (pair.journal_plans_dropped) out << "  journal rows dropped: " << pair.journal_plans_dropped << '\n';
        out << "  definition diagnostics: " << pair.definition_notes << '\n';
        for (const auto& trace : pair.players) {
            out << "player " << trace.id << ' ' << trace.faction << '\n';
            out << "  first: goal proposed " << tick_text(trace.first_goal_proposed) << "; goal selected " << tick_text(trace.first_goal_selected)
                << "; plan started " << tick_text(trace.first_plan_started) << "; script command " << tick_text(trace.first_script_order)
                << "; unit order accepted " << tick_text(trace.first_accepted_order) << "; unit moved >20 " << tick_text(trace.first_unit_moved)
                << "; shot at anyone " << tick_text(trace.first_shot_any) << "; shot at the enemy AI " << tick_text(trace.first_shot_enemy)
                << "; enemy unit killed " << tick_text(trace.first_enemy_killed) << "; capture " << tick_text(trace.first_capture)
                << "; construction started " << tick_text(trace.first_construction_started) << "; construction done "
                << tick_text(trace.first_construction_completed) << "; purchase " << tick_text(trace.first_purchase)
                << "; reinforcement landed " << tick_text(trace.first_reinforcement) << "; own unit lost " << tick_text(trace.first_unit_lost) << '\n';
            out << "  units: start " << trace.units_start << ", end " << trace.units_end << ", ever moved >20 " << trace.moved_ever
                << ", max displacement " << std::fixed << std::setprecision(1) << trace.max_displacement << '\n';
            out << "  credits: start " << trace.credits_start << ", end " << trace.credits_end << ", lowest sampled " << trace.credits_min
                << ", accepted build quotes " << trace.spend_quoted << '\n';
            out << "  counts: purchases " << trace.purchases << ", productions " << trace.productions << ", reinforcements " << trace.reinforcements
                << ", constructions " << trace.constructions << ", captures " << trace.captures << ", shots " << trace.shots
                << ", enemy losses " << trace.enemy_kills << ", own losses " << trace.losses << ", script errors " << trace.script_errors
                << ", thread failures " << trace.thread_failures << '\n';
            out << "  perception: distinct proposal targets: objects " << trace.object_targets.size() << ", other "
                << trace.other_targets.size();
            std::size_t shown = 0;
            for (const auto& target : trace.other_targets) { if (shown++ == 4) { out << " ..."; break; } out << ' ' << target; }
            out << '\n';
            counts(out, "plans started", trace.plans_started);
            counts(out, "plans ended", trace.plans_finished);
            counts(out, "plans failed to start", trace.plans_failed, 6);
            counts(out, "script commands", trace.verbs);
            counts(out, "script commands dropped", trace.verbs_dropped, 6);
            counts(out, "orders accepted", trace.orders_accepted);
            counts(out, "orders rejected", trace.orders_rejected, 6);
        }
        for (const auto& note : pair.notes) out << "  note: " << note.substr(0, 300) << '\n';
    }

    const Options& options_;
    const vfs::Vfs& files_;
    const data::Catalog& catalog_;
    scene::VfsAssetCache& cache_;
    std::map<TypeId, std::string> names_;
};

int run(int argc, char** argv) {
    const auto options = parse(argc, argv);
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return 77; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    const auto maps = take(skirmish::land_setup_maps(filesystem, loaded.catalog));
    std::vector<std::string> lobby;
    for (const auto& entry : skirmish::setup_factions(loaded.catalog)) lobby.push_back(entry.name);
    if (lobby.size() < 2) throw std::runtime_error("the catalog has fewer than two playable lobby factions");
    auto pairs = options.pairs;
    for (auto& pair : pairs) {
        for (auto* side : {&pair.first, &pair.second}) {
            const auto found = std::find_if(lobby.begin(), lobby.end(), [&](const auto& name) { return core::iequals(name, *side); });
            if (found == lobby.end()) throw std::runtime_error("not a lobby faction: " + *side);
            *side = *found;
        }
    }
    if (pairs.empty()) {
        const std::size_t count = std::min<std::size_t>(lobby.size(), 3);
        for (std::size_t i = 0; i < count; ++i)
            for (std::size_t j = i + 1; j < count; ++j) pairs.emplace_back(lobby[i], lobby[j]);
    }
    std::string map = options.map;
    if (map.empty()) {
        for (const auto& row : maps) {
            if (!row.unavailable.empty() || row.metadata.capacity != 2 || row.teams.size() < 2
                || row.teams[0].spawn_capacity.value_or(0) < 1 || row.teams[1].spawn_capacity.value_or(0) < 1) continue;
            map = row.path;
            break;
        }
    }
    if (map.empty()) throw std::runtime_error("no stock two-player land map");
    std::filesystem::create_directories(options.out);
    scene::VfsAssetCache cache(filesystem);
    Tracer tracer(options, filesystem, loaded.catalog, cache);
    std::ostringstream joined;
    bool ok = true;
    for (const auto& [a, b] : pairs) {
        const auto prepared = tracer.prepare(map, a, b);
        if (!prepared) {
            joined << "=== " << a << "_vs_" << b << ": the factions author no land forces on " << map << "\n";
            ok = false;
            continue;
        }
        const auto pair = tracer.run(*prepared, a, b);
        std::ifstream text(options.out / pair.label / "summary.txt");
        joined << text.rdbuf();
        if (pair.ticks != options.ticks && pair.decided == 0) ok = false;
        if (pair.players.size() != 2) ok = false;
    }
    // Runs with --pairs may share OUT_DIR in parallel: each keeps to its pair folder.
    if (options.pairs.empty()) std::ofstream(options.out / "summary.txt") << joined.str();
    if (options.check && !ok) { std::cerr << "FAIL: a land AI session did not start, step or run both AI players\n"; return 1; }
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    try { return run(argc, argv); }
    catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
