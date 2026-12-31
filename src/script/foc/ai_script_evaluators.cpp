// Generic Script_* perception evaluators (#1702, see ai_script_evaluators.hpp).

#include "ai_script_evaluators.hpp"
#include "discrete_distribution.hpp"

#include "ai_engine.hpp"
#include "ai_mode.hpp"
#include "galactic_ai_world.hpp"
#include "serial_request.hpp"
#include "tactical_ai_internal.hpp"

#include "eawr/sim/world.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <algorithm>
#include <atomic>
#include <functional>
#include <utility>

namespace eawr::script::foc::tactical_ai_detail {

namespace {

using authoritative::ScriptEvent;
using detail::Host;

constexpr std::string_view evaluator_directory = "DATA/SCRIPTS/EVALUATORS/";
constexpr std::string_view adapter_prefix = "EAWR/FOC_EVALUATOR/";
constexpr std::string_view parameter_prefix = "PARAMETER_SCRIPT_";

// Host glue, not a retail script: calls the evaluator under pcall so a failing Evaluate still
// reaches the cleanup, and leaves the outcome in globals the host reads. The arguments ride in a
// table (Lua 5.0 has no vararg expressions).
constexpr char adapter_tail[] = R"LUA(
function EAWR_Run_Evaluator()
    EAWR_Value = nil
    EAWR_Error = nil
    EAWR_Cleanup_Error = nil
    if Evaluate == nil then
        EAWR_Error = "the module defines no Evaluate"
    else
        local ok, value = pcall(Evaluate, unpack(EAWR_Arguments))
        if ok then EAWR_Value = value else EAWR_Error = tostring(value) end
    end
    if Evaluator_Clean_Up ~= nil then
        local ok, message = pcall(Evaluator_Clean_Up)
        if not ok then EAWR_Cleanup_Error = tostring(message) end
    end
end
)LUA";

std::string stem_of(std::string_view path) {
    const auto slash = path.rfind('/');
    std::string stem(path.substr(slash == std::string_view::npos ? 0 : slash + 1));
    const auto dot = stem.rfind('.');
    if (dot != std::string::npos) stem.resize(dot);
    return stem;
}

// Memo key part: a type tag, then the exact binary64 bits of a number or the length-prefixed text, so
// number 1 and string "1" (or "a|b" and "a","b") can never share a key.
std::string key_of(const ai::ParameterValue& value) {
    if (const auto* number = std::get_if<ai::Real>(&value)) return "n" + std::to_string(number->repr) + ";";
    const auto& text = std::get<std::string>(value);
    return "s" + std::to_string(text.size()) + ":" + text + ";";
}

// The planet reads of the galactic evaluators, from the completed galaxy the AI's perceptions read. A battle's evaluators
// take the battle's own calls instead (register_battle_object_bindings).
void register_galactic_planet_reads(authoritative::ScriptScheduler& scripts, const std::shared_ptr<Host>& host,
    std::vector<core::Diagnostic>& errors) {
    using authoritative::BindingContext;
    using authoritative::ValueList;
    const auto galaxy = [host]() -> std::shared_ptr<const sim::galactic::GalacticSnapshot> {
        const auto* world = dynamic_cast<const ai::GalacticWorld*>(host->ai_world.get());
        return world ? world->completed_world() : nullptr;
    };
    // GA-08, WGA-470: every planet of the galaxy, destroyed ones included, newest first.
    if (auto added = scripts.register_binding("FindPlanet.Get_All_Planets", [galaxy](BindingContext&, const ValueList&)
            -> core::Result<ValueList> {
        const auto snapshot = galaxy();
        if (!snapshot) return detail::fail("FindPlanet.Get_All_Planets: the galaxy is not available");
        std::vector<sim::galactic::PlanetId> ids;
        ids.reserve(snapshot->planets().size());
        for (const auto& row : snapshot->planets()) ids.push_back(row.id);
        std::sort(ids.begin(), ids.end(), std::greater<>{});
        std::vector<authoritative::Value> planets;
        planets.reserve(ids.size());
        for (const auto id : ids) planets.push_back(detail::handle(handle_game_object, id));
        return detail::one(authoritative::Value{std::move(planets)});
    }); !added) errors.push_back(added.error());
    // WGA-451: the planet's committed corruption, the fact Variable_Target.IsCorrupted reads. Any other object is a script
    // error, as in the AI's plans.
    if (auto added = scripts.register_method(handle_game_object, "Is_Corrupted", [galaxy](BindingContext&, const ValueList& arguments)
            -> core::Result<ValueList> {
        const auto* object = arguments.empty() ? nullptr : detail::as_handle(arguments[0], handle_game_object);
        const auto snapshot = galaxy();
        if (!object || !snapshot) return detail::fail("Is_Corrupted requires a planet of the galaxy");
        const auto is_object = [&](const auto id) { return id == object->id; };
        if (std::ranges::none_of(snapshot->planets(), [&](const auto& row) { return is_object(row.id); }))
            return detail::fail("Is_Corrupted -- object is not a planet.");
        const auto* economy = snapshot->economy_corruption();
        if (!economy) return detail::fail("Is_Corrupted: planet corruption state is not available");
        const auto found = std::ranges::find_if(economy->planets, [&](const auto& row) { return is_object(row.planet); });
        if (found == economy->planets.end()) return detail::fail("Is_Corrupted: planet corruption state is not available");
        return detail::one(detail::boolean(found->corruption != sim::galactic::corruption_fixture::Type::none));
    }); !added) errors.push_back(added.error());
}

} // namespace

struct ScriptEvaluators::Impl {
    struct Module {
        std::string path;       // logical path of the evaluator module as mounted
        std::string adapter;    // the generated root module
        std::uint64_t instance{};
        bool created{};
        bool faulted{};
        std::string fault;
    };
    std::shared_ptr<Host> host;
    std::map<std::string, Module> catalogue; // upper-case stem -> module
    std::optional<authoritative::ScriptScheduler> scheduler;
    std::uint64_t last_time_tick{};
    std::uint64_t sequence{};
    std::atomic<bool> busy{};
    // One AI turn's calls with equal inputs agree: the engine reads one completed view per tick. The GlobalValue answers a
    // galactic call read are inputs too: they differ between callers and change within a turn (WGA-525).
    struct Answer {
        Outcome outcome;
        ai::Engine::GlobalReads reads;
    };
    std::shared_ptr<const detail::WorldView> memo_view;
    std::map<std::string, Answer> memo;
    Stats stats;
    std::vector<authoritative::ScriptDiagnostic> faction_errors;
    PhaseSavepoint::Saved* phase{};
    bool phase_abandoned{};
    void retain_module(const std::string&, const Module&);
    void retain_memo_clear();
    void retire_memo(std::map<std::string, Answer>::iterator);
    void ensure_phase_scheduler();

    core::Result<void> ensure_instance(Module& module) {
        if (module.created) return core::Result<void>::success();
        retain_module(module.path, module);
        auto created = scheduler->create_instance(module.instance, module.adapter);
        if (!created) return created;
        module.created = true;
        ++stats.loaded;
        return core::Result<void>::success();
    }
};

struct ScriptEvaluators::PhaseSavepoint::Saved {
    Impl* owner{};
    const sim::PartitionExecutor* executor{};
    std::unique_ptr<authoritative::ScriptScheduler::PhaseSavepoint> scheduler;
    std::map<std::string, Impl::Module> modules;
    std::optional<std::map<std::string, Impl::Answer>> memo;
    std::vector<std::string> inserted_memos;
    std::map<std::string, Impl::Answer> retired_memos; // answers of before the phase that it dropped
    void restore_memo(std::map<std::string, Impl::Answer>& rows) {
        for (const auto& key : inserted_memos) rows.erase(key);
        rows.merge(retired_memos);
        inserted_memos.clear(); retired_memos.clear();
    }
    std::shared_ptr<const detail::WorldView> view;
    Stats stats;
    std::vector<authoritative::ScriptDiagnostic> faction_errors;
    std::uint64_t last_time{}, sequence{};
    bool settled{};
};
namespace {
core::Diagnostic evaluator_phase_error(std::string text) {
    core::Diagnostic error; error.code = "EAWR-GCAI-EVALUATOR-PHASE"; error.message = std::move(text); return error;
}
}
ScriptEvaluators::PhaseSavepoint::PhaseSavepoint(std::unique_ptr<Saved> saved) : saved_(std::move(saved)) {}
ScriptEvaluators::PhaseSavepoint::~PhaseSavepoint() {
    if (!saved_->settled) { saved_->owner->phase = nullptr; saved_->owner->phase_abandoned = true; }
}
std::size_t ScriptEvaluators::PhaseSavepoint::retained_modules() const noexcept { return saved_->modules.size(); }
core::Result<std::unique_ptr<ScriptEvaluators::PhaseSavepoint>> ScriptEvaluators::begin_phase(const sim::PartitionExecutor& executor) {
    if (impl_->phase || impl_->phase_abandoned || impl_->busy.load())
        return core::Result<std::unique_ptr<PhaseSavepoint>>::failure(evaluator_phase_error("evaluator phase needs its healthy idle owner"));
    auto saved = std::make_unique<PhaseSavepoint::Saved>(); saved->owner = impl_.get(); saved->executor = &executor;
    saved->faction_errors = impl_->faction_errors;
    saved->view = impl_->memo_view; saved->stats = impl_->stats; saved->last_time = impl_->last_time_tick; saved->sequence = impl_->sequence;
    auto token = std::unique_ptr<PhaseSavepoint>(new PhaseSavepoint(std::move(saved))); impl_->phase = token->saved_.get();
    return core::Result<std::unique_ptr<PhaseSavepoint>>::success(std::move(token));
}
void ScriptEvaluators::Impl::retain_module(const std::string& path, const Module& module) {
    if (phase) phase->modules.try_emplace(path, module);
}
void ScriptEvaluators::Impl::retain_memo_clear() {
    if (!phase || phase->memo) return;
    phase->memo.emplace(std::move(memo));
    phase->restore_memo(*phase->memo);
}
void ScriptEvaluators::Impl::retire_memo(const std::map<std::string, Answer>::iterator row) {
    if (phase && !phase->memo && std::ranges::find(phase->inserted_memos, row->first) == phase->inserted_memos.end())
        phase->retired_memos.insert(memo.extract(row));
    else memo.erase(row);
}
void ScriptEvaluators::Impl::ensure_phase_scheduler() {
    if (!phase || phase->scheduler || !scheduler) return;
    auto begun = scheduler->begin_phase(*phase->executor);
    if (!begun) throw EvaluatorInfrastructureError(begun.error().message);
    phase->scheduler = std::move(begun).value();
}
core::Result<void> ScriptEvaluators::PhaseSavepoint::commit() {
    if (saved_->settled || saved_->owner->phase != saved_.get() || saved_->owner->busy.load())
        return core::Result<void>::failure(evaluator_phase_error("evaluator phase is not idle and active"));
    if (saved_->scheduler) if (auto committed = saved_->scheduler->commit(); !committed) return committed;
    saved_->owner->phase = nullptr; saved_->settled = true; return core::Result<void>::success();
}
core::Result<void> ScriptEvaluators::PhaseSavepoint::rollback() {
    auto& owner = *saved_->owner;
    if (saved_->settled || owner.phase != saved_.get() || owner.busy.load())
        return core::Result<void>::failure(evaluator_phase_error("evaluator phase is not idle and active"));
    if (saved_->scheduler) if (auto restored = saved_->scheduler->rollback(); !restored) return restored;
    for (auto& [name, module] : owner.catalogue) {
        static_cast<void>(name);
        if (const auto old = saved_->modules.find(module.path); old != saved_->modules.end()) module = std::move(old->second);
    }
    if (saved_->memo) owner.memo = std::move(*saved_->memo);
    else saved_->restore_memo(owner.memo);
    owner.faction_errors = std::move(saved_->faction_errors);
    owner.memo_view = std::move(saved_->view); owner.stats = saved_->stats;
    owner.last_time_tick = saved_->last_time; owner.sequence = saved_->sequence;
    owner.phase = nullptr; saved_->settled = true; return core::Result<void>::success();
}
ScriptEvaluators::ScriptEvaluators(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
ScriptEvaluators::~ScriptEvaluators() = default;
std::vector<authoritative::ScriptDiagnostic> ScriptEvaluators::take_faction_errors() {
    return std::exchange(impl_->faction_errors, {});
}

core::Result<std::shared_ptr<ScriptEvaluators>> ScriptEvaluators::create(
    const std::shared_ptr<Host>& host, const ScriptModules& modules) {
    using Result = core::Result<std::shared_ptr<ScriptEvaluators>>;
    auto impl = std::make_unique<Impl>();
    impl->host = host;
    authoritative::ModuleManifest manifest;
    for (const auto& [path, bytes] : modules) {
        if (auto added = manifest.add(path, bytes); !added) return Result::failure(added.error());
        const auto normal = authoritative::ModuleManifest::normalise(path);
        if (!normal || !normal->starts_with(evaluator_directory) || !normal->ends_with(".LUA")) continue;
        const std::string_view rest = std::string_view(*normal).substr(evaluator_directory.size());
        if (rest.find('/') != std::string_view::npos) continue; // only the directory's own modules
        const std::string name = stem_of(*normal);
        if (name.empty() || impl->catalogue.contains(name)) continue;
        Impl::Module module;
        module.path = path;
        impl->catalogue.emplace(name, std::move(module));
    }
    std::uint64_t rank = 0;
    for (auto& [name, module] : impl->catalogue) {
        module.instance = ++rank;
        std::string root = module.path;
        if (const auto dot = root.rfind('.'); dot != std::string::npos) root.resize(dot);
        module.adapter = std::string(adapter_prefix) + name + ".LUA";
        const std::string text = "require(\"" + root + "\")\n" + adapter_tail;
        if (auto added = manifest.add(module.adapter, text); !added) return Result::failure(added.error());
    }
    if (impl->catalogue.empty()) return Result::success(std::shared_ptr<ScriptEvaluators>(new ScriptEvaluators(std::move(impl))));
    const bool galactic_host = host->ai_world && host->ai_world->goal_mode() == "GALACTIC";
    // DiscreteDistribution in the galactic evaluators (a battle's evaluators do not host it).
    if (galactic_host) {
        if (auto added = manifest.add(distribution::distribution_module, std::string(distribution::distribution_source)); !added)
            return Result::failure(added.error());
    }
    authoritative::SessionConfig config;
    config.seed = host->setup.seed;
    const bool galactic = host->ai_world && host->ai_world->goal_mode() == "GALACTIC";
    config.tick_duration = galactic ? authoritative::TickDuration{1, sim::galactic::galactic_frames_per_second}
        : authoritative::TickDuration{sim::tactical::tick_numerator, sim::tactical::tick_denominator};
    // GGL-03/PE-29: one synchronous query profile; upstream mode time is independent of invocation count.
    config.query_clock = true;
    config.script_directories = {"Data/Scripts/Library/", "Data/Scripts/GameObject/",
        galactic ? "Data/Scripts/AI/" : std::string(ai::ai_mode(host->setup.domain).script_directory)};
    auto scheduler = authoritative::ScriptScheduler::create(std::move(config), std::move(manifest));
    if (!scheduler) return Result::failure(scheduler.error());
    std::vector<core::Diagnostic> errors;
    register_globals(scheduler.value(), host, errors, true, !galactic, true);
    register_methods(scheduler.value(), host, errors);
    if (galactic_host) {
        if (auto added = distribution::register_discrete_distribution(scheduler.value()); !added) errors.push_back(added.error());
        register_galactic_planet_reads(scheduler.value(), host, errors);
    }
    register_battle_object_bindings(scheduler.value(), host, errors);
    register_tactical_presentation(scheduler.value(), host, errors);
    if (!errors.empty()) return Result::failure(errors.front());
    impl->scheduler.emplace(std::move(scheduler).value());
    return Result::success(std::shared_ptr<ScriptEvaluators>(new ScriptEvaluators(std::move(impl))));
}

bool ScriptEvaluators::known(std::string_view upper_name) const {
    return impl_->catalogue.find(std::string(upper_name)) != impl_->catalogue.end();
}

std::vector<std::string> ScriptEvaluators::names() const {
    std::vector<std::string> out;
    for (const auto& entry : impl_->catalogue) out.push_back(entry.first);
    return out;
}

const ScriptEvaluators::Stats& ScriptEvaluators::stats() const noexcept { return impl_->stats; }

ScriptEvaluators::Outcome ScriptEvaluators::evaluate(std::string_view upper_name, sim::tactical::PlayerId player,
    const ai::Target* target, const std::vector<ai::Binding>& bindings) {
    Impl& state = *impl_;
    if (state.phase_abandoned) throw EvaluatorInfrastructureError("unsettled evaluator phase");
    // #9731: inside the partitioned script service a perception binding that may be suspended (it opened a SerialRequestScope)
    // gets no answer here; it asks the scheduler to run the same call serially. Touches nothing else: before the call count
    // (a write shared by concurrent partitions), the memo and the catalogue. A call with no scope keeps the counted refusal below.
    if (auto* request = detail::SerialRequestScope::active();
        request != nullptr && state.host->script_service_active.load(std::memory_order_relaxed)) {
        request->raise();
        return Outcome{std::nullopt, {}};
    }
    ++state.stats.calls;
    const auto refuse = [&](std::string note) {
        ++state.stats.failures;
        return Outcome{std::nullopt, std::move(note)};
    };
    const auto found = state.catalogue.find(std::string(upper_name));
    if (found == state.catalogue.end()) return refuse("no evaluator module " + std::string(upper_name));
    Impl::Module& module = found->second;
    if (module.faulted) return refuse("evaluator unavailable: " + module.fault);
    const Host& host = *state.host;
    const auto view = host.ai_world && host.ai_world->goal_mode() == "GALACTIC" ? host.ai_world->view() : host.view;
    if (!view) return refuse("evaluator needs a completed world view");
    if (host.script_service_active.load(std::memory_order_relaxed) || host.in_object_turn)
        return refuse("evaluators run in the serial AI turn, not inside the partitioned script service");
    struct Busy {
        std::atomic<bool>& flag;
        bool entered;
        explicit Busy(std::atomic<bool>& value) : flag(value), entered(!value.exchange(true)) {}
        ~Busy() { if (entered) flag = false; }
    } busy(state.busy);
    if (!busy.entered) return refuse("evaluator call is already running");

    // The arguments are the script parameters in authored order (string and number alike).
    std::vector<authoritative::Value> arguments;
    std::string signature(upper_name);
    signature += '|' + std::to_string(player) + '|' + std::to_string(target ? target->id : 0);
    for (const ai::Binding& binding : bindings) {
        if (!binding.parameter.starts_with(parameter_prefix)) continue;
        if (const auto* number = std::get_if<ai::Real>(&binding.value)) arguments.push_back(detail::number(*number));
        else arguments.push_back(authoritative::Value::text(std::get<std::string>(binding.value)));
        signature += key_of(binding.value);
    }
    // WGA-496: players initialize one after another on one view, and an answer about a waiting one is not the later answer.
    if (const auto pending = host.engine != nullptr ? host.engine->ai_pending_count() : 0; pending != 0)
        signature += "|waiting" + std::to_string(pending);
    if (state.memo_view != view) {
        state.retain_memo_clear(); state.memo_view = view;
        state.memo.clear();
    }
    const ai::Engine* globals = host.ai_world && host.ai_world->goal_mode() == "GALACTIC" ? host.engine : nullptr;
    if (const auto memo = state.memo.find(signature); memo != state.memo.end()) {
        const ai::Engine::EvaluatorGlobals visible(globals);
        if (std::ranges::all_of(memo->second.reads, [&](const auto& read) { return globals->visible_global(read.first) == read.second; })) {
            ++state.stats.memo_hits;
            return memo->second.outcome;
        }
        state.retire_memo(memo);
    }

    ai::Engine::GlobalReads reads;
    bool wrote{}; // the original writes on every call, so an answer that came with a kept write is nobody's next answer
    const auto settle = [&](Outcome outcome) {
        if (!outcome.value) ++state.stats.failures;
        if (wrote) return outcome;
        if (state.phase && !state.phase->memo && !state.memo.contains(signature)) state.phase->inserted_memos.push_back(signature);
        state.memo.emplace(signature, Impl::Answer{outcome, std::move(reads)});
        return outcome;
    };
    const auto fault = [&](std::string message) {
        state.retain_module(module.path, module);
        module.faulted = true;
        module.fault = message;
        return settle(Outcome{std::nullopt, "evaluator unavailable: " + std::move(message)});
    };
    state.ensure_phase_scheduler(); state.retain_module(module.path, module);
    if (auto created = state.ensure_instance(module); !created) return fault(created.error().message);

    const std::uint64_t tick = state.scheduler->completed_tick() + 1;
    const auto event = [&](ScriptEvent::Kind kind, std::string name, std::optional<authoritative::Value> parameter) {
        ScriptEvent out;
        out.key = authoritative::EventKey{tick, authoritative::first_simulation_producer, module.instance, state.sequence++};
        out.target = module.instance;
        out.kind = kind;
        out.name = std::move(name);
        out.parameter = std::move(parameter);
        return out;
    };
    std::optional<authoritative::Value> target_value;
    if (target != nullptr) target_value = detail::handle(ai::handle_ai_target, target->id);
    for (auto queued : {
             event(ScriptEvent::Kind::assign, "PlayerObject", detail::handle(handle_player, player)),
             event(ScriptEvent::Kind::assign, "Target", std::move(target_value)),
             event(ScriptEvent::Kind::assign, "EAWR_Arguments", authoritative::Value{std::move(arguments)}),
             event(ScriptEvent::Kind::call, "EAWR_Run_Evaluator", std::nullopt)}) {
        if (auto submitted = state.scheduler->submit_event(std::move(queued)); !submitted)
            return fault(submitted.error().message);
    }
    authoritative::ServiceOptions options;
    options.time_tick = std::max(state.last_time_tick, view->tick);
    options.host_paced = [](std::uint64_t) { return true; }; // no thread pumping: a call, not a plan
    const sim::InlineExecutor executor;
    const ai::Engine::EvaluatorGlobals own_writes(globals, &reads);
    auto serviced = state.scheduler->service(executor, options);
    if (!serviced) return fault(serviced.error().message);
    state.last_time_tick = *options.time_tick;
    for (const auto& load : serviced.value().loads) state.stats.instructions += static_cast<std::uint64_t>(load.instructions);
    std::string note;
    for (const auto& diagnostic : serviced.value().diagnostics) {
        note += diagnostic.code + ": " + diagnostic.message + "; ";
        // Only actual Lua calls log, never a memo hit. Evaluator instance IDs are local to this scheduler.
        if (diagnostic.code == authoritative::codes::invalid_request && diagnostic.message.starts_with(detail::unknown_faction_prefix)) {
            state.faction_errors.push_back(diagnostic);
            state.faction_errors.back().script = module.path;
        }
    }
    if (std::find(serviced.value().removed_instances.begin(), serviced.value().removed_instances.end(), module.instance)
        != serviced.value().removed_instances.end()) {
        module.created = false;
        // PE-29: a script error of a host call (L-61) ends the script but fails this lookup only; the next one loads the
        // module again. Anything else that removes the instance (a limit, a host fault) switches the module off.
        const auto& exited = serviced.value().exited_instances;
        if (std::find(exited.begin(), exited.end(), module.instance) != exited.end())
            return settle(Outcome{std::nullopt, "evaluator error: " + note});
        return fault(note.empty() ? "the evaluator instance stopped" : note);
    }
    // An evaluator reads the world; a command it issued is dropped and fails the call. Two exceptions: a GlobalValue.Set of a
    // table is dropped (the mounted Remake team helper only caches what it computes again on the next call), and a
    // GlobalValue.Set of a plain value in a galactic player's decision turn is kept with that turn's effects (WGA-525).
    for (const auto& command : serviced.value().commands) {
        const bool table_write = command.verb == authoritative::global_value_command && (command.arguments.size() == 1
            || (command.arguments.size() == 2 && std::holds_alternative<authoritative::ValueList>(command.arguments[1].data)));
        if (table_write) continue;
        if (globals && command.verb == authoritative::global_value_command && globals->stage_evaluator_global(command)) {
            wrote = true;
            continue;
        }
        // Whether a write is kept depends on the caller, so this refusal is not an answer for the next caller on the same view.
        return refuse("evaluator issued command " + command.verb);
    }

    const auto value = state.scheduler->read_global(module.instance, "EAWR_Value");
    if (!value) return settle(Outcome{std::nullopt, value.error().message});
    if (value.value()) if (const auto* number = std::get_if<numeric::LuaNumber>(&value.value()->data))
        return settle(Outcome{ai::to_single(*number), std::move(note)});
    // Not a number: an error (message kept) or a result of another type. Never zero.
    const auto error = state.scheduler->read_global(module.instance, "EAWR_Error");
    if (error && error.value()) if (const auto* message = std::get_if<std::string>(&error.value()->data))
        return settle(Outcome{std::nullopt, "evaluator error: " + *message});
    return settle(Outcome{std::nullopt, "evaluator result is not a number"});
}

} // namespace eawr::script::foc::tactical_ai_detail
