#include "cli_internal.hpp"
#include "scenario_internal.hpp"
#include "eawr/sim/tactical/fighters.hpp"
#include "eawr/sim/tactical/pathfind.hpp"
#include <chrono>
#include "replay_check.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/core/json_text.hpp"
#include "eawr/platform/battle_scoring.hpp"
#include "eawr/platform/degradation_summary.hpp"
#include "eawr/platform/live_ai.hpp"
#include "eawr/platform/live_scripts.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/skirmish/setup.hpp"
#include "eawr/platform/model_facts.hpp"

#include "eawr/assets/map.hpp"
#include "skirmish_prepare.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <sstream>
#include <tuple>

namespace sim_headless::cli {

namespace {

// --ai-trace-out (#1702): what the AI decided and what became of the build pads, observed from the
// completed snapshots. It reads the run and changes nothing in it.
class AiTrace {
public:
    AiTrace(std::vector<std::pair<eawr::sim::tactical::PlayerId, std::string>> players,
        std::map<eawr::sim::tactical::TypeId, std::string> types)
        : players_(std::move(players)), types_(std::move(types)) {}

    void observe(const std::uint64_t tick, const std::vector<eawr::sim::tactical::UnitState>& units,
        const eawr::sim::tactical::TacticalSnapshot& snapshot) {
        namespace tactical = eawr::sim::tactical;
        for (const auto& event : snapshot.events()) {
            if (event.order != tactical::OrderKind::script_create_object
                || event.kind != tactical::EventKind::order_accepted || creations_.size() >= max_events) continue;
            for (const auto& account : snapshot.economy()) for (const auto& held : account.completed) {
                if (held.script_identity != event.unit) continue;
                std::ostringstream row;
                row << "{\"tick\":" << event.tick << ",\"player\":" << account.player
                    << ",\"type\":" << held.type << ",\"identity\":" << held.script_identity << '}';
                creations_.push_back(row.str());
            }
        }
        std::map<eawr::sim::EntityId, const tactical::UnitState*> by_id;
        for (const auto& unit : units) by_id.emplace(unit.entity_id, &unit);
        for (const auto& pad : snapshot.pads()) {
            const auto owner = by_id.find(pad.entity);
            if (owner == by_id.end()) continue;
            Row row;
            row.owner = owner->second->owner;
            row.under_construction = pad.state.under_construction;
            row.built = pad.state.constructed;
            if (const auto built = by_id.find(pad.state.constructed); built != by_id.end()) row.built_type = built->second->type_id;
            if (const auto under = by_id.find(pad.state.under_construction); under != by_id.end()) row.under_type = under->second->type_id;
            const auto [found, inserted] = pads_.try_emplace(pad.entity, row);
            if (inserted) {
                initial_.emplace(pad.entity, row);
                continue;
            }
            if (found->second == row) continue;
            if (events_.size() < max_events) {
                std::ostringstream line;
                line << "{\"tick\":" << tick << ",\"pad\":" << pad.entity << ",\"owner\":" << row.owner
                     << ",\"was_owner\":" << found->second.owner << ",\"under_construction\":" << row.under_construction
                     << ",\"under_type\":" << row.under_type << ",\"built\":" << row.built << ",\"built_type\":" << row.built_type << '}';
                events_.push_back(line.str());
            }
            found->second = row;
        }
        if (tick == 1 || tick % 300 == 0) {
            std::ostringstream line;
            line << "{\"tick\":" << tick << ",\"credits_raw\":{";
            bool comma = false;
            for (const auto& account : snapshot.economy()) {
                if (comma) line << ',';
                comma = true;
                line << '"' << account.player << "\":" << account.credits.raw();
            }
            line << "},\"economy\":[";
            comma = false;
            for (const auto& account : snapshot.economy()) {
                if (comma) line << ',';
                comma = true;
                line << "{\"player\":" << account.player << ",\"population\":" << account.population
                    << ",\"population_cap\":" << account.population_cap << ",\"tech_level\":" << account.tech_level
                    << ",\"pool\":[";
                for (std::size_t index = 0; index < account.pool.size(); ++index)
                    line << (index ? "," : "") << account.pool[index];
                line << "],\"queues\":[";
                for (std::size_t queue = 0; queue < account.queues.size(); ++queue) {
                    line << (queue ? ",[" : "[");
                    for (std::size_t index = 0; index < account.queues[queue].size(); ++index) {
                        const auto& entry = account.queues[queue][index];
                        line << (index ? "," : "") << "{\"type\":" << entry.type << ",\"station\":" << entry.station
                            << ",\"entry_id\":" << entry.entry_id << ",\"frames\":" << entry.frames
                            << ",\"complete_frame\":" << entry.complete_frame << '}';
                    }
                    line << ']';
                }
                line << "],\"lifetime\":{";
                bool lifetime_comma = false;
                for (const auto& [type, count] : account.lifetime) {
                    if (lifetime_comma) line << ',';
                    lifetime_comma = true;
                    line << '"' << type << "\":" << count;
                }
                line << "}}";
            }
            line << "],\"pad_owners\":{";
            comma = false;
            for (const auto& [pad, row] : pads_) {
                if (comma) line << ',';
                comma = true;
                line << '"' << pad << "\":" << row.owner;
            }
            line << "}}";
            samples_.push_back(line.str());
        }
    }

    [[nodiscard]] std::string json(const eawr::script::foc::AiJournal& journal, const std::uint64_t ticks) const {
        const auto quote = eawr::core::json_quote;
        std::ostringstream out;
        const auto& evaluators = journal.evaluators;
        out << "{\"ticks\":" << ticks << ",\"credit_scale\":" << eawr::sim::math::Fixed::scale
            << ",\"evaluators\":{\"calls\":" << evaluators.calls << ",\"memo_hits\":" << evaluators.memo_hits
            << ",\"failures\":" << evaluators.failures << ",\"modules_loaded\":" << evaluators.modules_loaded
            << ",\"instructions\":" << evaluators.instructions << "},\"players\":[";
        bool comma = false;
        for (const auto& [id, faction] : players_) {
            if (comma) out << ',';
            comma = true;
            out << "{\"id\":" << id << ",\"faction\":" << quote(faction) << '}';
        }
        out << "],\"types\":{";
        comma = false;
        for (const auto& [id, name] : types_) {
            if (comma) out << ',';
            comma = true;
            out << '"' << id << "\":" << quote(name);
        }
        out << "},\"plans_dropped\":" << journal.plans_dropped << ",\"plans\":[";
        comma = false;
        for (const auto& row : journal.plans) {
            if (comma) out << ',';
            comma = true;
            out << "{\"tick\":" << row.tick << ",\"player\":" << row.player << ",\"plan\":" << quote(row.plan)
                << ",\"goal\":" << quote(row.goal) << ",\"target\":" << quote(row.target)
                << ",\"event\":" << quote(row.event) << ",\"detail\":" << quote(row.detail) << '}';
        }
        out << "],\"pads_initial\":{";
        comma = false;
        for (const auto& [pad, row] : initial_) {
            if (comma) out << ',';
            comma = true;
            out << '"' << pad << "\":{\"owner\":" << row.owner << ",\"built\":" << row.built
                << ",\"built_type\":" << row.built_type << '}';
        }
        out << "},\"pad_events\":[";
        for (std::size_t index = 0; index < events_.size(); ++index) out << (index ? "," : "") << events_[index];
        out << "],\"samples\":[";
        for (std::size_t index = 0; index < samples_.size(); ++index) out << (index ? "," : "") << samples_[index];
        out << "],\"script_creations\":[";
        for (std::size_t index = 0; index < creations_.size(); ++index) out << (index ? "," : "") << creations_[index];
        out << "],\"proposals\":[";
        comma = false;
        for (const auto& [key, row] : journal.proposals) {
            static_cast<void>(key);
            if (comma) out << ',';
            comma = true;
            out << "{\"player\":" << row.player << ",\"goal\":" << quote(row.goal) << ",\"event\":" << quote(row.event)
                << ",\"reason\":" << quote(row.reason) << ",\"count\":" << row.count << ",\"first_tick\":" << row.first_tick
                << ",\"last_tick\":" << row.last_tick << ",\"targets\":[";
            for (std::size_t index = 0; index < row.targets.size(); ++index)
                out << (index ? "," : "") << quote(row.targets[index]);
            out << "],\"example\":" << quote(row.example_detail) << '}';
        }
        out << "]}\n";
        return out.str();
    }

private:
    static constexpr std::size_t max_events = 4096;
    struct Row {
        eawr::sim::tactical::PlayerId owner{};
        eawr::sim::EntityId under_construction{}, built{};
        eawr::sim::tactical::TypeId under_type{}, built_type{};
        friend bool operator==(const Row&, const Row&) = default;
    };
    std::vector<std::pair<eawr::sim::tactical::PlayerId, std::string>> players_;
    std::map<eawr::sim::tactical::TypeId, std::string> types_;
    std::map<eawr::sim::EntityId, Row> pads_, initial_;
    std::vector<std::string> events_, samples_, creations_;
};

// The two sessions of --replay-check-out, made by the battle runner's own factories.
template <class Replayed, class Repeated> class SessionsOf final : public ReplayCheckSessions {
public:
    SessionsOf(const Replayed& replayed, const Repeated& repeated) : replayed_(replayed), repeated_(repeated) {}
    eawr::core::Result<eawr::sim::tactical::TacticalSession> replay() const override { return replayed_(); }
    eawr::core::Result<eawr::script::authoritative::ScriptedTacticalSession> live() const override { return repeated_(); }

private:
    const Replayed& replayed_;
    const Repeated& repeated_;
};

// Opt-in diagnostic runner: reuse the production AI/scoring factories and the
// installed battle test's content setup. Tick-zero/export mode remains separate.
int run_ai_battle(const Options& options, const LoadedTables& loaded,
    const eawr::skirmish::Fixture& fixture, const eawr::skirmish::StartInputs& inputs,
    eawr::skirmish::SkirmishStart start) {
    namespace sk = eawr::skirmish;
    namespace tactical = eawr::sim::tactical;
    const auto fail = [](const eawr::core::Diagnostic& diagnostic) {
        std::cerr << eawr::core::format_diagnostic(diagnostic) << '\n';
        return 3;
    };
    const auto& tables = *loaded.tables;
    const auto humans = sk::human_slots(fixture);
    std::vector<eawr::core::Diagnostic> skipped;
    auto content = sk::session_content(tables, humans, {}, options.mod_root.empty()
        ? eawr::units::ContentErrors::strict : eawr::units::ContentErrors::skip_object, &skipped);
    if (!content) return fail(content.error());
    for (const auto& warning : skipped) std::cerr << eawr::core::format_diagnostic(warning) << '\n';
    if (!options.mod_root.empty()) std::cerr << "mod content: session bound, " << sk::content_load_summary(skipped) << '\n';
    {
        eawr::core::LoadNoteCollector collector;
        for (const auto& note : content.value().load_notes) collector.append(note);
        for (const auto& note : start.load_notes) collector.append(note);
        content.value().load_notes = collector.snapshot();
    }
    sk::drop_skipped_starts(start, skipped, &content.value().load_notes);
    eawr::core::degradation::record_load_notes(content.value().load_notes);
    for (const auto& note : content.value().load_notes) std::cerr << eawr::core::format_diagnostic(eawr::core::load_note_diagnostic(note)) << '\n';
    const auto skipped_types = sk::skipped_type_ids(skipped);
    sk::bind_skipped_types(start, skipped_types);
    if (auto bound = sk::bind_difficulty(content.value(), start, inputs); !bound) return fail(bound.error());
    auto fog = sk::fog_rules(inputs);
    if (!fog) return fail(fog.error());
    content.value().fog = fog.value();
    content.value().map_box = sk::map_box(inputs);
    auto economy = sk::economy_rules(start, inputs, tables);
    if (!economy) return fail(economy.error());
    std::vector<std::string> dropped;
    sk::drop_skipped_menu_options(economy.value(), skipped_types, &dropped);
    for (const auto& line : dropped) std::cerr << line << '\n';
    const bool tracing = !options.ai_trace_path.empty();
    const auto make_ai = [&](std::shared_ptr<eawr::script::foc::AiJournal> journal, const bool trace) {
        std::map<tactical::PlayerId, std::string> factions;
        std::set<tactical::PlayerId> human_seats;
        for (const auto& player : start.players) {
            factions.emplace(player.player.player_id, player.faction);
            if (player.human) human_seats.insert(player.player.player_id);
        }
        auto scoring = eawr::platform::BattleScoring::create(*loaded.filesystem, loaded.catalog->catalog,
            tables, std::move(factions), fixture.map, inputs.local_player, std::move(human_seats), start.setup.seed);
        if (!scoring) return eawr::core::Result<eawr::platform::LiveAi>::failure(scoring.error());
        return eawr::platform::live_ai(start, inputs, tables, *loaded.filesystem,
            std::shared_ptr<const eawr::platform::BattleScoring>(std::move(scoring).value()), std::move(journal), trace);
    };
    auto journal = std::make_shared<eawr::script::foc::AiJournal>();
    auto ai = make_ai(journal, tracing);
    if (!ai) return fail(ai.error());
    for (const auto& note : ai.value().load_notes) std::cerr << eawr::core::format_diagnostic(note) << '\n';
    const auto victory = sk::victory_rules(start, tables);
    const auto make_world = [&] {
        return tactical::TacticalSession::create(sk::recording_setup(fixture, start), content.value().sensors,
            content.value().durability, content.value().motion, content.value().fog, content.value().combat,
            victory, content.value().abilities, economy.value(), content.value().map_box);
    };
    auto world = make_world();
    if (!world) return fail(world.error());
    auto session = ai.value().scripts->wrap(std::move(world).value());
    if (!session) return fail(session.error());
    const eawr::platform::ThreadWorkerAdapter executor(options.workers);
    using DiagnosticKey = std::tuple<std::string, std::string, std::uint64_t, std::int64_t>;
    std::map<DiagnosticKey, std::pair<std::uint64_t, std::uint64_t>> diagnostics;
    std::set<std::tuple<tactical::PlayerId, std::string, std::string>> empty_taskforces;
    eawr::platform::ScriptFaultLedger script_faults;
    std::size_t plan_cursor = 0;
    std::uint64_t plan_dropped = 0;
    std::map<std::string, std::uint64_t> commands;
    std::map<eawr::sim::EntityId, eawr::sim::math::Vec3> positions;
    for (const auto& unit : session.value().world().units()) positions.emplace(unit.entity_id, unit.position);
    std::set<eawr::sim::EntityId> moved;
    std::vector<std::pair<tactical::PlayerId, std::string>> trace_players;
    for (const auto& player : start.players) trace_players.emplace_back(player.player.player_id, player.faction);
    std::map<tactical::TypeId, std::string> trace_types;
    if (tracing) for (const auto& type : tables.units)
        trace_types.emplace(eawr::assets::object_type_crc(type.id), type.id);
    AiTrace trace(std::move(trace_players), std::move(trace_types));
    std::uint64_t shots{}, hits{}, accepted{}, rejected{}, routed{};
    std::string final_hash;
    std::vector<std::string> world_hashes; // --replay-check-out
    std::ostringstream hashes;
    hashes << "tick,state-hash,world-state-hash\n";
    std::ostringstream command_log;
    command_log << "tick,issuer,script_sequence,verb,submitted,key_tick,key_player,key_sequence\n";
    std::map<tactical::TypeId, std::string> probe_names;
    std::map<tactical::TypeId, std::size_t> probe_baseline;
    if (!options.probe_carriers.empty()) for (const auto& unit : tables.units) probe_names.emplace(eawr::assets::object_type_crc(unit.id), unit.id);
    std::uint64_t probe_absorbed{}, probe_healed{}; // hits on a probe carrier a handler cancelled, and healed it
    std::set<eawr::sim::EntityId> probe_ids;
    for (std::uint64_t tick = 0; tick < options.ticks; ++tick) {
        auto result = session.value().step(executor);
        if (!result) return fail(result.error());
        if (!probe_names.empty()) {
            for (const auto& instance : result.value().world.snapshot->instances())
                for (const auto& type : options.probe_carriers)
                    if (instance.type_id == eawr::assets::object_type_crc(type)) probe_ids.insert(instance.entity_id);
            for (const auto& event : result.value().world.snapshot->combat_events()) {
                if (event.kind != tactical::CombatEventKind::projectile_hit || !probe_ids.contains(event.target)) continue;
                if ((event.outcome & tactical::hit_outcome_redirected) != 0U) ++probe_absorbed;
                if ((event.outcome & tactical::hit_outcome_absorbed) != 0U) ++probe_healed;
            }
            if (tick + 1 == options.ticks) std::cerr << "PROBE cancelled hits " << probe_absorbed
                << ", healed by absorb " << probe_healed << '\n';
        }
        if (!probe_names.empty() && (tick == 0 || tick + 1 == 31 || (tick + 1) % 300 == 0 || tick + 1 == options.ticks)) {
            std::map<tactical::TypeId, std::size_t> counts;
            for (const auto& instance : result.value().world.snapshot->instances()) ++counts[instance.type_id];
            if (tick == 0) probe_baseline = counts;
            std::cerr << "PROBE tick " << tick + 1 << ':';
            for (const auto& [type, count] : counts) {
                const auto base = probe_baseline.find(type);
                if (tick != 0 && base != probe_baseline.end() && base->second == count) continue;
                const auto name = probe_names.find(type);
                std::cerr << ' ' << (name == probe_names.end() ? "crc:" + std::to_string(type) : name->second) << '=' << count;
            }
            std::cerr << '\n';
        }
        final_hash = result.value().state_sha256;
        const auto dropped = journal->plans_dropped - plan_dropped;
        plan_cursor -= std::min<std::uint64_t>(plan_cursor, dropped);
        plan_dropped = journal->plans_dropped;
        for (; plan_cursor < journal->plans.size(); ++plan_cursor) {
            const auto& row = journal->plans[plan_cursor];
            if (row.event == "empty_taskforce") empty_taskforces.emplace(row.player, row.plan, row.detail);
        }
        hashes << result.value().world.completed_tick << ',' << final_hash << ','
            << result.value().world.state_sha256 << '\n';
        if (!options.replay_check_path.empty()) world_hashes.push_back(result.value().world.state_sha256);
        script_faults.record(result.value().scripts.tick, result.value().scripts.diagnostics);
        for (const auto& diagnostic : result.value().scripts.diagnostics) {
            auto& row = diagnostics[{diagnostic.code, diagnostic.message, diagnostic.instance, diagnostic.thread}];
            if (row.first++ == 0) row.second = diagnostic.tick;
        }
        for (const auto& command : result.value().script_input) {
            ++commands[command.command.verb];
            if (command.submitted) ++routed;
            if (!options.commands_path.empty()) command_log << result.value().world.completed_tick << ',' << command.command.issuer << ',' << command.command.sequence << ','
                << command.command.verb << ',' << (command.submitted ? 1 : 0) << ',' << command.key.tick << ','
                << command.key.player_id << ',' << command.key.sequence << '\n';
        }
        for (const auto& event : result.value().world.snapshot->events()) {
            if (event.kind == tactical::EventKind::order_accepted) ++accepted;
            if (event.kind == tactical::EventKind::order_rejected) ++rejected;
        }
        for (const auto& event : result.value().world.snapshot->combat_events()) {
            if (event.kind == tactical::CombatEventKind::weapon_fired) ++shots;
            if (event.kind == tactical::CombatEventKind::projectile_hit) ++hits;
        }
        const auto units = session.value().world().units();
        for (const auto& unit : units) {
            const auto [before, inserted] = positions.emplace(unit.entity_id, unit.position);
            if (!inserted && before->second != unit.position) moved.insert(unit.entity_id);
        }
        if (tracing) trace.observe(tick + 1, units, *result.value().world.snapshot);
        if ((tick + 1) % 300 == 0) std::cerr << "AI battle tick " << tick + 1 << ", routed " << routed
            << ", shots " << shots << ", hits " << hits << '\n';
    }
    // Retained payload storage, excluding allocator/control-block overhead. Inline string
    // bytes already belong to each vector entry; only external buffers add storage.
    std::size_t catalog_type_count = 0, catalog_type_bytes = 0;
    if (const auto& names = inputs.catalog_types) {
        catalog_type_count = names->size();
        catalog_type_bytes = sizeof(*names) + names->capacity() * sizeof(names->front());
        for (const auto& [name, id] : *names) {
            (void)id;
            const auto data = reinterpret_cast<std::uintptr_t>(name.data());
            const auto object = reinterpret_cast<std::uintptr_t>(&name);
            if (data < object || data >= object + sizeof(name)) catalog_type_bytes += name.capacity() + 1;
        }
    }
    const auto quote = eawr::core::json_quote;
    std::ostringstream report;
    report << "{\"ticks\":" << session.value().completed_tick() << ",\"state_hash\":" << quote(final_hash)
        << ",\"catalog_type_count\":" << catalog_type_count << ",\"catalog_type_bytes\":" << catalog_type_bytes
        << ",\"routed_commands\":" << routed << ",\"accepted_orders\":" << accepted
        << ",\"rejected_orders\":" << rejected << ",\"moved_units\":" << moved.size()
        << ",\"shots\":" << shots << ",\"hits\":" << hits
        << ",\"remaining_units\":" << session.value().world().units().size() << ",\"winner\":";
    if (const auto& outcome = session.value().world().outcome()) report << outcome->winner;
    else report << "null";
    report << ",\"commands\":{";
    bool comma = false;
    for (const auto& [verb, count] : commands) {
        if (comma) report << ',';
        comma = true;
        report << quote(verb) << ':' << count;
    }
    report << "},\"diagnostics\":[";
    comma = false;
    for (const auto& [key, counts] : diagnostics) {
        if (comma) report << ',';
        comma = true;
        const auto& [code, message, instance, thread] = key;
        report << "{\"code\":" << quote(code) << ",\"message\":" << quote(message)
            << ",\"instance\":" << instance << ",\"thread\":" << thread
            << ",\"count\":" << counts.first << ",\"first_tick\":" << counts.second << '}';
    }
    report << "],\"empty_taskforces\":[";
    comma = false;
    for (const auto& [player, plan, taskforce] : empty_taskforces) {
        if (comma) report << ',';
        comma = true;
        report << "{\"player\":" << player << ",\"plan\":" << quote(plan)
            << ",\"taskforce\":" << quote(taskforce) << '}';
    }
    report << "]}\n";
    std::vector<eawr::platform::PublishedFile> outputs{{"AI report", options.ai_report_path, report.str()}};
    if (!options.hash_path.empty()) outputs.push_back({"AI hashes", options.hash_path, hashes.str()});
    if (!options.commands_path.empty()) outputs.push_back({"AI commands", options.commands_path, command_log.str()});
    if (tracing) outputs.push_back({"AI trace", options.ai_trace_path, trace.json(*journal, session.value().completed_tick())});
    if (!options.census_path.empty()) {
        auto census = sk::census_json(start.setup, &start, content.value().sensors);
        if (!census) return fail(census.error());
        outputs.push_back({"census output", options.census_path, std::move(census).value()});
    }
    if (!options.replay_out_path.empty()) {
        auto bytes = tactical::write_replay(session.value().record());
        if (!bytes) return fail(bytes.error());
        outputs.push_back({"replay output", options.replay_out_path, std::string(bytes.value().begin(), bytes.value().end())});
    }
    if (options.replay_check_path.empty()) return publish(outputs);
    const auto recording = session.value().record();
    std::map<tactical::TypeId, std::string> type_names;
    for (const auto& type : tables.units) type_names.emplace(eawr::assets::object_type_crc(type.id), type.id);
    const auto replayed = [&] {
        return tactical::TacticalSession::from_replay(recording, content.value().sensors, content.value().durability,
            content.value().motion, content.value().fog, content.value().combat, victory, content.value().abilities,
            economy.value(), content.value().map_box);
    };
    using Scripted = eawr::core::Result<eawr::script::authoritative::ScriptedTacticalSession>;
    const auto repeated = [&]() -> Scripted {
        auto again = make_ai({}, false);
        if (!again) return Scripted::failure(again.error());
        auto fresh = make_world();
        if (!fresh) return Scripted::failure(fresh.error());
        return again.value().scripts->wrap(std::move(fresh).value());
    };
    const SessionsOf sessions(replayed, repeated);
    auto check = check_replay({world_hashes, recording, sessions, executor, type_names});
    if (!check) return fail(check.error());
    std::cerr << "replay check: " << (check.value().equal ? "equal" : "DIFFERENT") << ' ' << check.value().json;
    outputs.push_back({"replay check", options.replay_check_path, check.value().json});
    const auto published = publish(outputs);
    return published != 0 || check.value().equal ? published : 5;
}

} // namespace

// The pinned M2 table: the default load every recording without a selected map is built and replayed against.
[[nodiscard]] static std::optional<eawr::core::Diagnostic> load_default_tables(LoadedTables& loaded) {
    eawr::scene::VfsAssetCache cache(*loaded.filesystem);
    eawr::platform::ModelFactsScope facts(*loaded.filesystem, cache, true); // EAWR_FACTS_CACHE_DIR names a store; none: plain decode
    eawr::units::LoadInput unit_input;
    unit_input.catalog = &loaded.catalog->catalog;
    unit_input.filesystem = &*loaded.filesystem;
    unit_input.model = facts.lookup();
    auto tables = eawr::units::load_unit_tables(unit_input);
    facts.finish();
    if (!tables) return tables.error();
    loaded.tables.emplace(std::move(tables).value());
    return std::nullopt;
}

[[nodiscard]] eawr::core::Result<std::unique_ptr<LoadedTables>> load_tables(const Options& options, const bool default_tables) {
    using LoadResult = eawr::core::Result<std::unique_ptr<LoadedTables>>;
    auto loaded = std::make_unique<LoadedTables>();
    const std::filesystem::path root(options.game_root);
    std::vector<eawr::vfs::MountSpec> specs;
    auto roots = eawr::vfs::mod_chain_roots(options.mod_root);
    roots.emplace_back("expansion", root / "corruption" / "Data");
    roots.emplace_back("base", root / "GameData" / "Data");
    auto chain = eawr::vfs::resolve_manifest_chain(roots);
    if (!chain) return LoadResult::failure(chain.error());
    for (auto& manifest : chain.value()) specs.push_back(std::move(manifest.mount));
    auto filesystem = eawr::vfs::Vfs::mount(specs);
    if (!filesystem) return LoadResult::failure(filesystem.error());
    if (options.report_mod_mounts) {
        std::cerr << "sim_headless: mounted roots=[";
        for (std::size_t index = 0; index < specs.size(); ++index) {
            if (index) std::cerr << ',';
            const auto text = specs[index].data_root.generic_u8string();
            std::cerr << eawr::core::json_quote(std::string(reinterpret_cast<const char*>(text.data()), text.size()));
        }
        std::cerr << "]\n";
    }
    loaded->filesystem.emplace(std::move(filesystem).value());
    auto catalog = eawr::data::load_catalog_strict(*loaded->filesystem,
        options.mod_root.empty() ? eawr::data::Profile::foc : eawr::data::Profile::remake);
    if (!catalog) return LoadResult::failure(catalog.error());
    if (!catalog.value().health.clean()) {
        std::cerr << "sim_headless: catalog load: " << eawr::data::describe_load_health(catalog.value().health) << '\n';
    }
    for (const auto& diagnostic : catalog.value().diagnostics) {
        std::cerr << eawr::core::format_diagnostic(diagnostic) << '\n';
    }
    loaded->catalog.emplace(std::move(catalog).value());
    if (!default_tables) return LoadResult::success(std::move(loaded));
    if (auto failure = load_default_tables(*loaded)) return LoadResult::failure(*failure);
    return LoadResult::success(std::move(loaded));
}

// Replay-v2 runs the tactical session. Every output is staged until the whole run succeeds.
int run_scenario_mode(const Options& options) {
    const auto build = eawr::platform::current_executable_sha256();
    if (!build) {
        return report_io_error(options.trace_path, "could not hash the running executable", 4);
    }
    auto run = sim_headless::run_scenario(options.scenario_path, options.game_root, options.workers, *build);
    if (!run) {
        std::cerr << eawr::core::format_diagnostic(run.error()) << '\n';
        return 3;
    }
    for (const auto& warning : run.value().warnings) {
        std::cerr << "warning: " << warning << '\n';
    }
    std::vector<eawr::platform::PublishedFile> outputs;
    outputs.push_back({"trace output", options.trace_path, run.value().trace_csv});
    outputs.push_back({"trace header", trace_header_path(options.trace_path).string(), run.value().trace_header});
    if (!options.hash_path.empty()) {
        outputs.push_back({"hash output", options.hash_path, run.value().hashes_csv});
    }
    if (!options.combat_path.empty()) {
        outputs.push_back({"combat output", options.combat_path, run.value().combat_csv});
    }
    if (!options.replay_out_path.empty()) {
        if (run.value().staged) {
            std::cerr << "error: --replay-out: the scenario spawns or removes units, which a replay does not record\n";
            return 2;
        }
        outputs.push_back({"replay output", options.replay_out_path,
            std::string(run.value().replay.begin(), run.value().replay.end())});
    }
    return publish(outputs);
}

// DEV-66 measurement. Keep a close pair, then collect a scattered pair on
// each axis. The ordered final yaw is zero, so model X is across and Y along.
static int parking_census(const Options& options) {
    namespace t = eawr::sim::tactical;
    using eawr::sim::math::Fixed;
    const auto fixed = [](std::int64_t n) { return Fixed::from_raw(n * Fixed::scale); };
    const auto real = [](Fixed n) { return static_cast<double>(n.raw()) / Fixed::scale; };
    const auto fail = [](const eawr::core::Diagnostic& diagnostic) {
        std::cerr << eawr::core::format_diagnostic(diagnostic) << '\n';
        return 3;
    };
    std::ostringstream report;
    report << "[";
    bool first = true;
    const bool reverse = options.skirmish == "about-face";
    for (bool mod : {false, true}) {
        if (mod && (reverse || options.mod_root.empty())) continue;
        auto source = options;
        if (!mod) source.mod_root.clear();
        auto loaded = load_tables(source, false);
        if (!loaded) return fail(loaded.error());
        eawr::scene::VfsAssetCache cache(*loaded.value()->filesystem);
        eawr::units::LoadInput input;
        input.catalog = &loaded.value()->catalog->catalog;
        input.filesystem = &*loaded.value()->filesystem;
        input.model = cache.access().model;
        input.script_named_types = false;
        input.types = {"Star_Destroyer", mod ? "Acclamator" : "Acclamator_Assault_Ship",
            "Tartan_Patrol_Cruiser"};
        auto tables = eawr::units::load_unit_tables(input);
        if (!tables) return fail(tables.error());
        auto motion = eawr::units::motion_table(tables.value());
        if (!motion) return fail(motion.error());
        if (!mod) {
            // Identical fleet orders in the same process, alternating which
            // layout runs first. Exclude content loading and session creation.
            eawr::skirmish::SetupMapQuery query;
            query.minimum_capacity = 8;
            const auto maps = eawr::skirmish::setup_maps(*input.filesystem, *input.catalog, query);
            if (!maps) return fail(maps.error());
            const auto map = std::find_if(maps.value().begin(), maps.value().end(),
                [](const auto& entry) { return entry.unavailable.empty(); });
            if (map == maps.value().end()) {
                std::cerr << "No stock eight-player space map\n";
                return 3;
            }
            const auto box = eawr::skirmish::map_box_of(*input.filesystem, *input.catalog, map->path);
            if (!box) return fail(box.error());
            t::TacticalSetup battle;
            battle.content_identity = eawr::units::content_identity(tables.value());
            battle.space_fleet_grouping = true;
            std::vector<t::PlayerCommand> orders;
            const auto type = eawr::battle::type_id("Tartan_Patrol_Cruiser");
            for (t::PlayerId player = 1; player <= 8; ++player) {
                battle.players.push_back({player, player, 1, t::player_flag_commandable});
                for (unsigned group = 0; group < 3; ++group) {
                    const auto lane = static_cast<std::int64_t>((player - 1) * 3 + group);
                    const auto y = lane * 440 - 5060;
                    // Each player sends one compact group to the map edge
                    // (clamped places) and two scattered groups into open space.
                    const bool edge = group == 0 && box.value().move_bounds.has_value();
                    const auto target = reverse ? fixed(-2400) : edge ? box.value().move_bounds->max_x : fixed(2400);
                    t::PlayerCommand move{{2, player, reverse ? group + 1 : group}, {}, t::MovePayload{{target, fixed(y), {}}}};
                    for (int ship = 0; ship < 6; ++ship) {
                        const auto id = static_cast<eawr::sim::EntityId>(battle.units.size() + 1);
                        // Keep every reversing group compact enough for FM-04.
                        const auto x = reverse ? 2400 + (ship / 2 - 1) * 140 : -4800 + ship * (edge ? 140 : 640);
                        const auto row = reverse ? y + (ship % 2 ? 70 : -70) : y;
                        battle.units.push_back({id, type, player, {fixed(x), fixed(row), {}}});
                        battle.units.back().garrison_enabled = false;
                        move.units.push_back(id);
                    }
                    orders.push_back(std::move(move));
                }
            }
            struct Probe final : t::PathSearchProbe {
                std::uint64_t points{}, repairs{}, adjusted{}, groups{}, checks{};
                std::chrono::steady_clock::time_point started;
                double slowest_pass{};
                void fleet_check_started() noexcept override { started = std::chrono::steady_clock::now(); }
                void fleet_checked(eawr::sim::EntityId, const t::CollisionWorld&, std::size_t count, std::size_t) noexcept override {
                    ++groups;
                    slowest_pass = std::max(slowest_pass,
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
                    checks += count;
                }
                void fleet_passed(eawr::sim::EntityId, Fixed, Fixed) noexcept override { ++adjusted; }
                std::uint64_t now() noexcept override { return 0; }
                void searched(const t::PathSearchStats& stats) noexcept override {
                    points += stats.endpoint_points;
                    if (stats.fleet_repair) ++repairs;
                }
            };
            for (int round = 0; round < (reverse ? 12 : 6); ++round) for (int arm = 0; arm < 2; ++arm) {
                const auto trial = round % 6;
                if (round == 6 && arm == 0) {
                    orders.resize(1);
                    battle.units.resize(orders.front().units.size());
                }
                battle.circle_parking = !reverse && arm == trial % 2;
                battle.legacy_fleet_wheel = reverse && arm == trial % 2;
                auto session = t::TacticalSession::create(battle, {}, {}, motion.value(), {}, {}, {}, {}, {}, box.value());
                if (!session) return fail(session.error());
                for (const auto& order : orders)
                    if (auto result = session.value().submit(order); !result) return fail(result.error());
                eawr::sim::InlineExecutor executor;
                Probe probe;
                double longest = 0;
                const unsigned samples = reverse ? static_cast<unsigned>(orders.size()) + 16 : 16;
                std::vector<double> tick_ms(samples);
                unsigned last_plan = 0;
                std::uint64_t peak_checks = 0;
                unsigned slow_tick = 0;
                std::uint64_t peak = 0, total = 0, repairs = 0, slow_repairs = 0;
                for (unsigned tick = 0; tick < samples; ++tick) {
                    const auto previous = probe.checks;
                    if (reverse && tick == 2 && session.value().space_movement_rules().sides != t::SpaceMovementRules{}.sides)
                        return 3;
                    probe.points = probe.repairs = 0;
                    t::set_path_search_probe(&probe);
                    const auto begin = std::chrono::steady_clock::now();
                    const auto result = session.value().step(executor);
                    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
                    t::set_path_search_probe(nullptr);
                    if (!result) return fail(result.error());
                    tick_ms[tick] = elapsed;
                    peak_checks = std::max(peak_checks, probe.checks - previous);
                    if (reverse && !last_plan && tick >= 2 && std::all_of(orders.begin(), orders.end(), [&](const auto& order) {
                        return std::all_of(order.units.begin(), order.units.end(), [&](const auto id) {
                            const auto path = session.value().motion_state(id);
                            return path && path->kind == t::MotionKind::path && !path->nodes.empty();
                        });
                    })) last_plan = tick;
                    if (elapsed > longest) { longest = elapsed; slow_tick = tick; slow_repairs = probe.repairs; }
                    repairs += probe.repairs;
                    total += probe.points;
                    peak = std::max(peak, probe.points);
                }
                if (!first) report << ",";
                first = false;
                report << "\n{";
                if (reverse) {
                    report << "\"tick_ms\":[";
                    for (unsigned i = 0; i < samples; ++i) report << (i ? "," : "") << tick_ms[i];
                    report << "],\"pass_ms\":" << probe.slowest_pass << ",\"last_plan\":" << last_plan << ",\"peak_checks\":" << peak_checks << ",";
                }
                if (reverse) report << "\"wheel\":" << battle.legacy_fleet_wheel
                    << ",\"checked\":" << probe.groups << ",\"checks\":" << probe.checks << ",\"adjusted\":" << probe.adjusted << ",";
                report << "\"map\":" << eawr::core::json_quote(map->path) << ",\"groups\":" << orders.size()
                       << ",\"ships\":" << battle.units.size() << ",\"trial\":" << trial
                       << ",\"circle\":" << battle.circle_parking << ",\"max_ms\":" << longest
                       << ",\"tick\":" << slow_tick << ",\"peak_points\":" << peak << ",\"points\":" << total
                       << ",\"slow_tick_repairs\":" << slow_repairs << ",\"repairs\":" << repairs << "}";
            }
        }
        if (reverse) continue;
        for (const auto& name : input.types) {
            const auto* type = tables.value().find(name);
            const auto id = eawr::battle::type_id(name);
            const bool squad = type && type->kind == eawr::units::UnitKind::squadron;
            if (!type || (!squad && !motion.value().find(id))) {
                std::cerr << "No mobile body for " << name << '\n';
                continue;
            }
            for (int layout = 0; layout < (squad ? 1 : 3); ++layout) for (bool circle : {true, false}) {
                const bool along = layout == 2;
                t::TacticalSetup setup;
                setup.content_identity = eawr::units::content_identity(tables.value());
                setup.players = {{1, 1, 1, t::player_flag_commandable}};
                setup.space_fleet_grouping = setup.debug_permitted = true;
                const auto spread = layout == 0 ? 500 : 3000;
                for (int sign : {-1, 1}) {
                    const auto dx = along ? sign * spread : 0;
                    const auto dy = along ? 0 : sign * spread;
                    setup.units.push_back({sign < 0 ? 1U : 2U, id, 1, {fixed(-4500 + dx), fixed(dy), {}}});
                    setup.units.back().garrison_enabled = false;
                }
                // Some mods field two craft as one Tartan squadron. Move two
                // teams together and observe the two ships in the first team.
                const auto* hull = type;
                eawr::sim::EntityId left_id = 1, right_id = 2;
                if (squad) {
                    scenario_detail::Labels labels;
                    for (std::size_t n = 0; n < 2; ++n) {
                        const auto company = setup.units[n];
                        auto team = scenario_detail::squadron_craft(*type, tables.value(), company, {}, setup, name, labels);
                        if (!team) return fail(team.error());
                        setup.squadrons.push_back(std::move(team).value());
                    }
                    const auto& pair = setup.squadrons.front().members;
                    if (pair.size() != 2 || type->members[0].craft != type->members[1].craft) return 3;
                    left_id = pair[0];
                    right_id = pair[1];
                    hull = tables.value().find(type->members[0].craft);
                    if (!hull) return 3;
                }
                auto session = t::TacticalSession::create(setup, {}, {}, motion.value());
                if (!session) return fail(session.error());
                if (circle) {
                    t::PlayerCommand change{{0, 1, 0}, {}, t::BattleCheatPayload{t::BattleCheatKind::movement,
                        static_cast<std::uint32_t>(t::MovementPart::sides), Fixed::scale}};
                    change.debug = true;
                    if (auto result = session.value().submit(change); !result) return fail(result.error());
                }
                t::PlayerCommand order{{2, 1, circle ? 1U : 0U}, {1, 2}, t::MovePayload{{}, false, false, Fixed{}}};
                if (squad) order.payload = t::MovePayload{};
                if (auto result = session.value().submit(order); !result) return fail(result.error());
                eawr::sim::InlineExecutor executor;
                auto previous = setup.units;
                unsigned still = 0;
                for (unsigned tick = 0; tick < 30000 && still < 120; ++tick) {
                    if (auto result = session.value().step(executor); !result) return fail(result.error());
                    const auto left = session.value().unit_state(left_id);
                    const auto right = session.value().unit_state(right_id);
                    if (!left || !right) {
                        std::cerr << "Parking pair lost a ship for " << name << " on tick " << tick << '\n';
                        return 3;
                    }
                    if (squad) {
                        const auto* team = session.value().find_squadron_state(1);
                        still = tick > 5 && team && team->mode == t::SquadronMode::idle ? still + 1 : 0;
                    } else {
                        still = *left == previous[0] && *right == previous[1] && left->position != setup.units[0].position
                            && right->position != setup.units[1].position ? still + 1 : 0;
                    }
                    previous[0] = *left;
                    previous[1] = *right;
                }
                const auto a = previous[0].position;
                const auto b = previous[1].position;
                const double dx = real(b.x) - real(a.x), dy = real(b.y) - real(a.y);
                const double distance = std::hypot(dx, dy);
                if (distance == 0 || !still) {
                    std::cerr << "Parking pair failed to settle for " << name << " layout " << layout << '\n';
                    continue;
                }
                const auto reach = [&](const t::UnitState& ship, double sign) {
                    const auto pose = eawr::sim::math::to_matrix(ship.rotation, {});
                    const auto& rows = pose.value().rows;
                    double extent = 0;
                    const auto project = [&](const auto& p) {
                        const auto axis = [&](std::size_t i) {
                            return -real(p.y) * real(rows[i][0]) + real(p.x) * real(rows[i][1]) + real(p.z) * real(rows[i][2]);
                        };
                        extent = std::max(extent, sign * (dx * axis(0) + dy * axis(1)) / distance);
                    };
                    for (const auto& mesh : hull->collision_meshes)
                        for (const auto& p : mesh.triangles.vertices()) project(p);
                    if (hull->collision_meshes.empty() && hull->collision) {
                        for (auto x : {hull->collision->min.x, hull->collision->max.x})
                            for (auto y : {hull->collision->min.y, hull->collision->max.y})
                                for (auto z : {hull->collision->min.z, hull->collision->max.z}) project(eawr::sim::math::Vec3{x, y, z});
                    }
                    return extent * real(hull->scale_factor.value_or(fixed(1)));
                };
                const auto gap = distance - reach(previous[0], 1) - reach(previous[1], -1);
                std::cout << "parking " << mod << ' ' << name << ' ' << layout << ' ' << circle << ' '
                          << distance << ' ' << gap << '\n';
                if (!first) report << ",";
                first = false;
                report << "\n{\"mod\":" << mod << ",\"unit\":" << eawr::core::json_quote(name)
                       << ",\"squadron\":" << squad << ",\"layout\":" << layout << ",\"circle\":" << circle << ",\"still\":" << still
                       << ",\"a\":[" << real(a.x) << ',' << real(a.y) << "],\"b\":[" << real(b.x) << ',' << real(b.y)
                       << "],\"centre\":" << distance << ",\"gap\":" << gap << "}";
            }
        }
    }
    return publish({{"parking census", options.census_path, report.str() + "\n]\n"}});
}

// --skirmish m2: tick zero from the FoC installation (FoC over base EaW, read-only).
int run_skirmish(const Options& options) {
    namespace skirmish = eawr::skirmish;
    if (options.skirmish == "parking" || options.skirmish == "about-face") return parking_census(options);
    const auto fail = [](const eawr::core::Diagnostic& diagnostic) {
        std::cerr << eawr::core::format_diagnostic(diagnostic) << '\n';
        return 3;
    };
    // #628: the trace covers every load the skirmish start makes.
    std::optional<eawr::data::tag_trace::Recording> recording;
    if (!options.tag_trace_path.empty()) recording.emplace();
    auto loaded = load_tables(options, false);
    if (!loaded) return fail(loaded.error());
    const auto& filesystem = *loaded.value()->filesystem;
    const auto& catalog = loaded.value()->catalog->catalog;
    if (!options.setup_inventory_path.empty()) {
        skirmish::SetupMapQuery query;
        query.custom.reset(); // Inventory both authored and custom space maps.
        auto maps = skirmish::setup_maps(filesystem, catalog, query);
        if (!maps) return fail(maps.error());
        std::ostringstream out;
        out << "{\"factions\":[";
        const auto factions = skirmish::setup_factions(catalog);
        for (std::size_t i = 0; i < factions.size(); ++i)
            out << (i ? "," : "") << eawr::core::json_quote(factions[i].name);
        out << "],\"maps\":[";
        for (std::size_t i = 0; i < maps.value().size(); ++i) {
            const auto& map = maps.value()[i];
            out << (i ? "," : "") << "{\"path\":" << eawr::core::json_quote(map.path)
                << ",\"unavailable\":" << eawr::core::json_quote(map.unavailable) << ",\"teams\":[";
            for (std::size_t j = 0; j < map.teams.size(); ++j) {
                const auto& team = map.teams[j];
                out << (j ? "," : "") << "{\"team\":" << team.team << ",\"factions\":[";
                for (std::size_t k = 0; k < team.factions.size(); ++k)
                    out << (k ? "," : "") << eawr::core::json_quote(team.factions[k]);
                out << "]}";
            }
            out << "]}";
        }
        out << "]}\n";
        return publish({{"setup inventory output", options.setup_inventory_path, out.str()}});
    }
    // #4589: a mod start may name its own space map; the map's actual SHA-256 is bound as the viewer's lobby does.
    skirmish::Fixture selected = skirmish::m2_fixture();
    if (!options.map_path.empty() || !options.seat1_faction.empty() || !options.slots.empty() || options.seed || options.credits) {
        skirmish::FixtureOptions fixture_options;
        if (!options.map_path.empty()) fixture_options.map = options.map_path;
        if (options.seed) fixture_options.seed = options.seed;
        if (!options.slots.empty()) fixture_options.slots = options.slots;
        else if (!options.seat1_faction.empty()) {
            fixture_options.slots = std::vector<skirmish::LobbySlot>{
                {1, options.seat1_faction, options.seat1_team.value_or(0), !options.both_ai, {}},
                {2, options.seat2_faction, options.seat2_team.value_or(1), false, {}}};
        }
        auto bound = skirmish::fixture_from_options(fixture_options, filesystem, catalog);
        if (!bound) return fail(bound.error());
        selected = std::move(bound).value();
        if (options.credits) {
            // The lobby's credits choice; every other match option keeps its default (the viewer's --eawr-skirmish-credits).
            auto match = skirmish::read_match_defaults(filesystem);
            if (!match) return fail(match.error());
            const auto credits = eawr::sim::math::Fixed::from_integer(*options.credits);
            if (!credits) return fail(credits.error());
            match.value().credits = credits.value();
            match.value().pre_built_base = selected.pre_built_base;
            match.value().free_starting_units = selected.free_starting_units;
            selected.match = std::move(match).value();
        }
    }
    const auto& fixture = selected;
    // #9787: a start that selects a map (--map) loads that map's unit tables the way the viewer start does
    // (src/platform/net/skirmish_prepare.cpp): the closure follows the map's placed object types, so the start inputs
    // recognise every space prop the map places (WHZ-01). The plain M2 start (no --map) keeps the pinned M2 table its
    // committed recording, content identity and replay were built against.
    namespace prepare = eawr::presentation::godot_backend;
    const bool map_tables = !options.map_path.empty();
    std::string table_failure;
    if (map_tables) {
        auto selected_tables = prepare::load_start_tables(filesystem, catalog, table_failure, fixture.map, true);
        if (!selected_tables) {
            std::cerr << "error: " << table_failure << '\n';
            return 3;
        }
        loaded.value()->tables.emplace(std::move(*selected_tables));
    } else if (auto failure = load_default_tables(*loaded.value())) {
        return fail(*failure);
    }
    auto& tables = *loaded.value()->tables;
    auto inputs = skirmish::read_start_inputs(fixture, filesystem, catalog, tables);
    if (!inputs) return fail(inputs.error());
    // SSU-02: an AI-only diagnostic still selects a local view explicitly; this is not a human seat.
    if (!fixture.slots.empty() && std::ranges::none_of(fixture.slots, [](const auto& slot) { return slot.human; }))
        inputs.value().local_player = fixture.slots.front().slot;
    // SC-01 / #5304: the selected start can require types outside the M2 roots.
    // Share the viewer's collector and retain the start's own table bytes when none are missing.
    auto missing = skirmish::missing_start_types(fixture, inputs.value(), tables);
    for (const auto& type : options.probe_carriers) missing.insert(type); // #5559
    if (!missing.empty()) {
        if (map_tables) {
            auto extended = prepare::load_start_tables(filesystem, catalog, table_failure, fixture.map, true, missing);
            if (!extended) {
                std::cerr << "error: " << table_failure << '\n';
                return 3;
            }
            tables = std::move(*extended);
        } else {
            eawr::scene::VfsAssetCache cache(filesystem);
            eawr::platform::ModelFactsScope facts(filesystem, cache, true);
            eawr::units::LoadInput unit_input;
            unit_input.catalog = &catalog;
            unit_input.filesystem = &filesystem;
            unit_input.model = facts.lookup();
            unit_input.space_map = fixture.map;
            for (const auto type : eawr::units::pinned_m2_types()) unit_input.types.emplace_back(type);
            unit_input.types.insert(unit_input.types.end(), missing.begin(), missing.end());
            for (const auto type : eawr::units::pinned_m2_obstacles()) unit_input.obstacles.emplace_back(type);
            auto extended = eawr::units::load_unit_tables(unit_input);
            facts.finish();
            if (!extended) return fail(extended.error());
            tables = std::move(extended).value();
        }
        inputs.value().tables = &tables;
    }
    auto start = skirmish::build_start(fixture, inputs.value());
    if (!start) return fail(start.error());
    for (const auto& type : options.probe_carriers) { // #5559: one carrier per probe type, beside seat 1's first unit
        const auto anchor = std::find_if(start.value().units.begin(), start.value().units.end(),
            [](const auto& unit) { return unit.state.owner == 1; });
        if (anchor == start.value().units.end()) {
            std::cerr << "error: --probe-carrier: seat 1 has no unit to place the carrier beside\n";
            return 3;
        }
        eawr::battle::StartUnit probe = *anchor;
        probe.state.entity_id = static_cast<eawr::sim::EntityId>(start.value().units.size() + 1U);
        probe.state.type_id = eawr::assets::object_type_crc(type);
        probe.state.position.x = eawr::sim::math::Fixed::from_raw(
            probe.state.position.x.raw() + static_cast<std::int64_t>(start.value().units.size() + 1U) * 2500 * eawr::sim::math::Fixed::scale);
        probe.type = type;
        probe.role = eawr::battle::UnitRole::fleet;
        probe.state.garrison_enabled = true;
        probe.craft = 0;
        probe.craft_type.clear();
        start.value().setup.units.push_back(probe.state);
        start.value().units.push_back(std::move(probe));
    }
    if (!options.ai_report_path.empty()) return run_ai_battle(options, *loaded.value(), fixture, inputs.value(), std::move(start).value());
    // The unit tables' sensor table (#68) drives the tick-zero snapshot's visibility.
    const auto sensors = skirmish::sensor_table(tables);
    auto session = eawr::sim::tactical::TacticalSession::create(start.value().setup, sensors);
    if (!session) return fail(session.error());
    if (!options.mod_root.empty()) {
        // #4589: a mod's session binds the same lenient content as the viewer's live battle: a unit type
        // whose rows fail is skipped and listed, and the session still starts.
        std::vector<eawr::core::Diagnostic> skipped;
        std::vector<eawr::sim::tactical::PlayerId> humans;
        for (const auto& player : start.value().players) {
            if (player.lobby && player.human) humans.push_back(player.player.player_id);
        }
        auto content = skirmish::session_content(tables, humans, {}, eawr::units::ContentErrors::skip_object, &skipped);
        if (!content) return fail(content.error());
        for (const auto& warning : skipped) std::cerr << "warning: mod content: " << eawr::core::format_diagnostic(warning) << '\n';
        {
            eawr::core::LoadNoteCollector collector;
            for (const auto& note : content.value().load_notes) collector.append(note);
            for (const auto& note : start.value().load_notes) collector.append(note);
            content.value().load_notes = collector.snapshot();
        }
        skirmish::drop_skipped_starts(start.value(), skipped, &content.value().load_notes);
        eawr::core::degradation::record_load_notes(content.value().load_notes);
        for (const auto& note : content.value().load_notes)
            std::cerr << eawr::core::format_diagnostic(eawr::core::load_note_diagnostic(note)) << '\n';
        skirmish::bind_skipped_types(start.value(), skirmish::skipped_type_ids(skipped)); // recordings carry the skip set
        auto modded = eawr::sim::tactical::TacticalSession::create(start.value().setup, content.value().sensors,
            content.value().durability, content.value().motion, std::nullopt, content.value().combat,
            eawr::sim::tactical::VictoryRules{}, content.value().abilities);
        if (!modded) return fail(modded.error());
        // Tick-zero export keeps its sensor-only hash contract, using the retained placements.
        session = eawr::sim::tactical::TacticalSession::create(start.value().setup, sensors);
        if (!session) return fail(session.error());
        std::cerr << "mod content: session bound, " << skirmish::content_load_summary(skipped) << '\n';
    }

    std::vector<eawr::platform::PublishedFile> outputs;
    if (recording) {
        outputs.push_back({"tag trace output", options.tag_trace_path,
            eawr::data::tag_trace::to_json(recording->finish())});
    }
    if (!options.census_path.empty()) {
        auto census = skirmish::census_json(start.value().setup, &start.value(), sensors);
        if (!census) return fail(census.error());
        outputs.push_back({"census output", options.census_path, std::move(census).value()});
    }
    if (!options.replay_out_path.empty()) {
        eawr::sim::tactical::TacticalReplay replay;
        replay.setup = skirmish::recording_setup(fixture, start.value());
        replay.final_tick_count = options.ticks;
        auto bytes = eawr::sim::tactical::write_replay(replay);
        if (!bytes) return fail(bytes.error());
        outputs.push_back({"replay output", options.replay_out_path,
            std::string(bytes.value().begin(), bytes.value().end())});
    }
    list_start(std::cout, start.value(), session.value().state_sha256());
    return publish(outputs);
}

} // namespace sim_headless::cli
