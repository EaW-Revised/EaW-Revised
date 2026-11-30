// Contracts of Player.Is_Neutral and EvaluateTypeList in a tactical script (OPC-C1, OPC-C2; docs/behaviour/tactical-lookup-helpers.md).
// The world is the synthetic contract fixture; the production bindings run on it.
#include "foc_ai_contract_fixtures.hpp"
#include "tactical_ai_world.hpp"
#include "tactical_ai_internal.hpp"
#include "eawr/platform/sim_workers.hpp"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace foc_contract {

namespace {

struct LookupWorld {
    World world;
    std::unique_ptr<auth::ScriptScheduler> scripts;
    std::uint64_t sequence{};

    LookupWorld() {
        // Player 3 is a neutral faction's player; the map of players holds pointers, so it is rebuilt after the vector grows.
        world.host->setup.players.reserve(4);
        world.host->setup.players.push_back(foc::AiPlayer{3, "PIRATES", true, false, ""});
        world.host->players.clear();
        for (const foc::AiPlayer& player : world.host->setup.players) world.host->players.emplace(player.player, &player);
    }
    bool start() {
        auth::ModuleManifest manifest;
        const auto added = manifest.add("LOOKUP.LUA", R"LUA(
            function Neutral(player) result = player.Is_Neutral() end
            function Eval(a, b, c) result = EvaluateTypeList(a, b, c) done = true end
            function EvalTwo(a, b) EvaluateTypeList(a, b) end
            function MakeList() list = WeightedTypeList.Create() end
        )LUA");
        expect(added.has_value(), "OPC-C: script fixture loads");
        auto created = auth::ScriptScheduler::create({}, std::move(manifest));
        expect(created.has_value(), "OPC-C: scheduler starts");
        if (!added || !created) return false;
        scripts = std::make_unique<auth::ScriptScheduler>(std::move(created.value()));
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(*scripts, world.host, errors);
        foc::tactical_ai_detail::register_methods(*scripts, world.host, errors);
        expect(errors.empty(), "OPC-C: production bindings register");
        expect(scripts->create_instance(1, "LOOKUP.LUA").has_value(), "OPC-C: a script instance");
        return errors.empty();
    }
    std::optional<auth::ServiceReport> call(const std::string& name, auth::ValueList arguments) {
        auth::ScriptEvent event;
        event.key = {scripts->completed_tick() + 1, foc::producer_foc_engine, 1, sequence++};
        event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = name;
        event.arguments = std::move(arguments);
        expect(scripts->submit_event(std::move(event)).has_value(), "OPC-C: call queues");
        const eawr::sim::InlineExecutor executor;
        auto report = scripts->service(executor);
        expect(report.has_value(), "OPC-C: call services");
        if (!report) return std::nullopt;
        return std::move(report.value());
    }
    std::optional<auth::Value> global(const std::string& name) {
        const auto value = scripts->read_global(1, name);
        return value && value.value() ? std::optional<auth::Value>(*value.value()) : std::nullopt;
    }
};

auth::Value player_handle(const std::uint64_t id) { return auth::Value{auth::Handle{foc::handle_player, id}}; }
bool is_boolean(const std::optional<auth::Value>& value, const bool expected) {
    if (!value) return false;
    const auto* flag = std::get_if<bool>(&value->data);
    return flag != nullptr && *flag == expected;
}
bool is_nil(const std::optional<auth::Value>& value) { return value && std::holds_alternative<std::monostate>(value->data); }
bool one_fault(const std::optional<auth::ServiceReport>& report) { return report && report->diagnostics.size() == 1; }

} // namespace

void lookup_helper_bindings() {
    LookupWorld fixture;
    if (!fixture.start()) return;
    // OPC-C1: Is_Neutral answers the faction's neutral flag; a player the battle does not know answers false.
    auto report = fixture.call("Neutral", {player_handle(3)});
    expect(report && report->diagnostics.empty() && is_boolean(fixture.global("result"), true), "OPC-C1: a neutral faction's player is neutral");
    report = fixture.call("Neutral", {player_handle(1)});
    expect(report && report->diagnostics.empty() && is_boolean(fixture.global("result"), false), "OPC-C1: an ordinary player is not neutral");
    report = fixture.call("Neutral", {player_handle(9)});
    expect(report && report->diagnostics.empty() && is_boolean(fixture.global("result"), false), "OPC-C1: an unknown player is not neutral");

    // OPC-C2: EvaluateTypeList checks its arguments like the original and otherwise notes the gap and answers nil.
    expect(fixture.call("MakeList", {}).has_value(), "OPC-C2: a type list is created");
    const auto list = fixture.global("list");
    const auto target = auth::Value{auth::Handle{foc::ai::handle_ai_target, 5}};
    if (!list) { expect(false, "OPC-C2: the list is a value"); return; }
    report = fixture.call("Eval", {player_handle(1), target, *list});
    expect(report && report->diagnostics.size() == 1 && report->diagnostics.front().code == auth::codes::unsupported_api
            && is_nil(fixture.global("result")) && fixture.global("done").has_value(),
        "OPC-C2: a well-formed call notes the gap, answers nil and the script goes on");
    report = fixture.call("Eval", {player_handle(1), auth::Value::text("nowhere"), *list});
    expect(report && report->diagnostics.empty() && is_nil(fixture.global("result")),
        "OPC-C2: a second parameter that is no AI target answers nothing without an error");
    expect(one_fault(fixture.call("EvalTwo", {player_handle(1), target})), "OPC-C2: two parameters are a script error");
    expect(one_fault(fixture.call("Eval", {auth::Value::text("x"), target, *list})), "OPC-C2: a first parameter that is no player is a script error");
    expect(one_fault(fixture.call("Eval", {player_handle(1), target, auth::Value::text("x")})),
        "OPC-C2: a third parameter that is no weighted type list is a script error");

    // OPC-C2: with an engine attached, a target the engine no longer holds is a script error (the "target is gone" check).
    ai::Engine engine(fixture.world.host, {}, {});
    fixture.world.host->engine = &engine;
    // Without the check the call would fall through to the unsupported-API note, which is also one diagnostic: assert the
    // code and the text, so the case fails when the check is removed.
    report = fixture.call("Eval", {player_handle(1), target, *list});
    expect(report && report->diagnostics.size() == 1 && report->diagnostics.front().code != auth::codes::unsupported_api
            && report->diagnostics.front().message.find("no longer exists") != std::string::npos,
        "OPC-C2: an AI target whose object is gone is a script error (not the unsupported-API note)");
    fixture.world.host->engine = nullptr;
}

} // namespace foc_contract
