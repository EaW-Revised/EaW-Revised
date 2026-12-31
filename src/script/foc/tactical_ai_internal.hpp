#pragma once

// Private seams between the tactical AI host, Lua bindings, orders and loading.

#include "ai_engine.hpp"
#include "host.hpp"

#include "eawr/vfs/vfs_fwd.hpp"

#include <iosfwd>
#include <map>

namespace eawr::script::foc::tactical_ai_detail {

using HostPtr = std::shared_ptr<detail::Host>;
inline constexpr std::string_view pending_debit = "foc.pending_debit";
inline constexpr std::string_view turn_grant = "foc.turn_grant";
core::Result<void> resolve_commands(detail::Host& host, authoritative::ServiceReport& report);

// TL-28 (order_blocks.cpp): the blocks of the scripts' object orders. take adds this service's, service ends those whose
// order is over in the host's view, and the native save carries them; read refuses a malformed table.
void take_order_blocks(detail::Host& host, const authoritative::ServiceReport& report);
void service_order_blocks(detail::Host& host);
void write_order_blocks(std::ostream& out, const std::map<std::uint64_t, detail::OrderBlock>& blocks);
bool read_order_blocks(std::istream& in, std::uint64_t tick, std::map<std::uint64_t, detail::OrderBlock>& blocks);

inline authoritative::RandomStream object_phase_random(std::uint64_t seed, std::uint64_t tick, std::uint64_t instance) {
    return {seed, tick | authoritative::object_phase_random_domain, instance};
}
core::Result<std::string> native_configuration(const AiSetup&);

// SOS-01/45: resolved Lua_Script data admits modules, including mod renames.
// Attachment separately respects existing native ownership until the
// same-turn lifecycle migration; unsupported APIs diagnose when Lua runs.
inline bool admitted_object_script(std::string_view name) {
    return !name.empty();
}

// MAT-23: the setup's map objects that are no unit but run an object script, hint objects first, each list in its order.
inline std::vector<const AiHintObject*> scripted_map_objects(const AiSetup& setup) {
    std::vector<const AiHintObject*> out;
    for (const auto* list : {&setup.hint_objects, &setup.map_objects})
        for (const AiHintObject& object : *list)
            if (is_hint_object(object.entity) && object.position && admitted_object_script(object.lua_script))
                out.push_back(&object);
    return out;
}
// Their script allocation: above every simulation identity and inside the bound a script creation's identity allows.
inline constexpr std::uint64_t first_map_object_allocation = std::uint64_t{1} << 35;

core::Result<void> service_objects(const sim::PartitionExecutor& executor, const HostPtr& host,
    authoritative::ScriptScheduler& scripts, std::uint64_t& sequence,
    std::vector<authoritative::ScriptDiagnostic>& diagnostics, std::uint32_t& active, std::uint32_t& pumps, bool schedule = true);

// The first live battle object whose type is the named one (nil when there is none); Find_First_Object and FindPlanet share it.
core::Result<authoritative::ValueList> first_object_of_type(detail::Host& host, authoritative::BindingContext& context,
    const std::string& name);

authoritative::Binding noop();
// Retail exposes the same tactical health query under Get_Hull and Get_Health.
authoritative::Binding hull_query(const HostPtr& host);
// tactical_world_queries=false leaves out the globals that read the tactical battle view (Find_First_Object); a galactic
// scheduler passes false because the galactic freestore registers its own Find_First_Object there.
// evaluator=true is the perception evaluators' own scheduler: its EvaluatePerception has no value for a player whose galactic AI
// has not initialized yet (WGA-496), and its instance ids are module ranks, never a player's free store.
void register_globals(authoritative::ScriptScheduler& scripts, const HostPtr& host,
    std::vector<core::Diagnostic>& errors, bool install_type_lists = true, bool tactical_world_queries = true, bool evaluator = false);
void register_methods(authoritative::ScriptScheduler& scripts, const HostPtr& host,
    std::vector<core::Diagnostic>& errors, bool install_type_lists = true);
bool battle_bindings_enabled(const HostPtr& host);
void register_battle_distribution(authoritative::ScriptScheduler& scripts, const HostPtr& host,
    std::vector<core::Diagnostic>& errors);
// The object methods only a battle scheduler binds (tactical_object_bindings.cpp); a galactic scheduler gets none.
void register_battle_object_bindings(authoritative::ScriptScheduler& scripts, const HostPtr& host,
    std::vector<core::Diagnostic>& errors);
// The shared staging of a script creation (Create_Generic_Object, Spawn_Unit, Spawn_Special_Weapon): validates, queues one
// ordered, replayed creation command and answers its base reference. `units` also admits a squadron or lone craft type.
// `reinforcement` marks a story battle's Reinforce_Unit for the campaign return (tactical::script_creation_reinforcement and
// _kept; TL-20), or a Spawn_Unit creation that faces the map origin (tactical::script_creation_faces_origin, SSU-06); zero
// for every other creation. A Reinforce_Unit that obeys the reinforcement rules adds tactical::script_creation_obey_rules;
// Reinforce_Unit and Spawn_Unit add tactical::script_creation_population.
core::Result<std::uint64_t> stage_script_creation(const HostPtr& host, authoritative::BindingContext& context, const std::string& verb,
    const AiType* type, const std::optional<sim::math::Vec3>& position, const authoritative::Handle* owner, bool units,
    std::uint32_t reinforcement = 0);
// The type a name string or type handle argument names; null when it names none.
const AiType* named_type(const detail::Host& host, const authoritative::Value& value);
// The presentation verbs only a battle scheduler binds (tactical_presentation_bindings.cpp): story camera, fades, environment.
void register_tactical_presentation(authoritative::ScriptScheduler& scripts, const HostPtr& host,
    std::vector<core::Diagnostic>& errors);
core::Result<authoritative::TacticalOrder> translate_order(const authoritative::ScriptCommand& command);
// A script that cannot load or whose root chunk fails is not a host failure. This is an allow-list of the codes a script's
// own content can raise: a chunk that is not in the manifest or does not parse (module_rejected), a failing root chunk
// (script_error), a spent instruction budget, an identity or logical quota. Every other code, the host's own refusals
// (invalid_request, session_abort) and any code added later, is not a script fault and keeps refusing (FH-17).
inline bool is_script_fault_code(const std::string_view code) {
    return authoritative::codes::is_script_content_fault(code);
}
inline bool is_script_fault(const core::Diagnostic& error) { return is_script_fault_code(error.code); }
// With `script_faults` set, a contrast loader that faults is recorded there (what it set before the fault stays set,
// as engine calls take effect when made) and the load succeeds; without it the fault is the load's failure.
core::Result<void> load_contrast(detail::Host& host, const ScriptModules& modules,
    std::vector<std::string>* script_faults = nullptr);
// The directories load_contrast's scheduler searches.
std::vector<std::string> contrast_script_directories();
// Every module of those directories read from the mounted view. A host that has no module map of its own passes this
// one, so `require` inside PGAICommands resolves whatever the mounted library holds (ML-31, ML-38, L-03a) and no
// fixed module list stands between the scripts and their data.
core::Result<ScriptModules> read_contrast_modules(const vfs::Vfs& files);
core::Result<std::vector<ai::PlanDef>> load_plans(const HostPtr& host, const ai::AiData& catalog,
    const ScriptModules& modules, std::vector<std::string>& notes,
    const std::set<std::string>* selected_goals = nullptr, std::vector<std::string>* summary = nullptr,
    std::vector<std::string>* registered_names = nullptr);
ai::ConverterFunction converters(const HostPtr& host);

} // namespace eawr::script::foc::tactical_ai_detail
