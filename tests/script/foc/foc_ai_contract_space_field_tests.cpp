// Contract of Find_Nearest_Space_Field in a tactical space script: the nearest live map field of the requested kinds by
// planar distance, nil when none, script errors for malformed calls and outside space mode. The world is the synthetic
// contract fixture; the production binding runs on it.
#include "../../support/env.hpp"
#include "foc_ai_contract_fixtures.hpp"
#include "tactical_ai_world.hpp"
#include "tactical_ai_internal.hpp"
#include "eawr/platform/sim_workers.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace foc_contract {

namespace {

constexpr eawr::sim::EntityId asteroid_near = 50;
constexpr eawr::sim::EntityId nebula_mid = 51;
constexpr eawr::sim::EntityId storm_far = 52;
constexpr eawr::sim::EntityId asteroid_tie = 53; // same distance as asteroid_near, listed later
constexpr tactical::TypeId asteroid_type = 70;
constexpr tactical::TypeId nebula_type = 71;
constexpr tactical::TypeId storm_type = 72;
constexpr tactical::TypeId plain_type = 73; // not a field
constexpr eawr::sim::EntityId hidden_field = 80; // a hidden script-held row of a field type, nearer than every map field
constexpr eawr::sim::EntityId far_field = 81;
constexpr eawr::sim::EntityId probe = 60;

struct FieldWorld {
    World world;
    std::unique_ptr<auth::ScriptScheduler> scripts;
    std::uint64_t sequence{};

    static void place(World& world, const eawr::sim::EntityId id, const tactical::TypeId type, const int x, const int y) {
        ai::ViewUnit row;
        row.id = id;
        row.type = type;
        row.owner = 1;
        row.visible_to = 3;
        row.position = eawr::sim::math::Vec3{eawr::sim::math::Fixed::from_integer(x).value(),
            eawr::sim::math::Fixed::from_integer(y).value(), {}};
        world.view->units.push_back(row);
    }
    FieldWorld() {
        place(world, asteroid_near, asteroid_type, 100, 0);
        place(world, nebula_mid, nebula_type, 0, 300);
        place(world, storm_far, storm_type, -900, 0);
        place(world, asteroid_tie, asteroid_type, -100, 0);
        place(world, probe, plain_type, 0, 0);
        world.host->setup.space_field_kinds = {{asteroid_type, foc::ai_space_field_asteroid}, {nebula_type, foc::ai_space_field_nebula},
            {storm_type, foc::ai_space_field_ion_storm}};
    }
    bool start() {
        auth::ModuleManifest manifest;
        const auto added = manifest.add("FIELD.LUA", R"LUA(
            function Nearest(a, b) found = Find_Nearest_Space_Field(a, b) end
            function NearestDefault(a) found = Find_Nearest_Space_Field(a) end
            function NoArguments() Find_Nearest_Space_Field() end
            function ThreeArguments(a) Find_Nearest_Space_Field(a, 'Nebula', 1) end
        )LUA");
        expect(added.has_value(), "SF: script fixture loads");
        auto created = auth::ScriptScheduler::create({}, std::move(manifest));
        expect(created.has_value(), "SF: scheduler starts");
        if (!added || !created) return false;
        scripts = std::make_unique<auth::ScriptScheduler>(std::move(created.value()));
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(*scripts, world.host, errors);
        expect(errors.empty(), "SF: production bindings register");
        expect(scripts->create_instance(1, "FIELD.LUA").has_value(), "SF: a script instance");
        return errors.empty();
    }
    // A script error ends the instance (L-61); the calls after it go to a fresh one.
    std::uint64_t instance = 1;
    std::optional<auth::ServiceReport> call(const std::string& name, auth::ValueList arguments) {
        auth::ScriptEvent event;
        event.key = {scripts->completed_tick() + 1, foc::producer_foc_engine, instance, sequence++};
        event.target = instance;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = name;
        event.arguments = std::move(arguments);
        expect(scripts->submit_event(std::move(event)).has_value(), "SF: call queues");
        const eawr::sim::InlineExecutor executor;
        auto report = scripts->service(executor);
        expect(report.has_value(), "SF: call services");
        if (!report) return std::nullopt;
        const auto& removed = report.value().removed_instances;
        if (std::find(removed.begin(), removed.end(), instance) != removed.end())
            expect(scripts->create_instance(++instance, "FIELD.LUA").has_value(), "SF: a fresh script instance");
        return std::move(report.value());
    }
    std::optional<auth::Value> global(const std::string& name) {
        const auto value = scripts->read_global(instance, name);
        return value && value.value() ? std::optional<auth::Value>(*value.value()) : std::nullopt;
    }
};

auth::Value text(const std::string& value) { return auth::Value::text(value); }
auth::Value object_handle(const eawr::sim::EntityId id) { return auth::Value{auth::Handle{foc::handle_game_object, id}}; }
bool is_nil(const std::optional<auth::Value>& value) { return value && std::holds_alternative<std::monostate>(value->data); }
bool is_object(const std::optional<auth::Value>& value, const eawr::sim::EntityId id) {
    if (!value) return false;
    const auto* handle = std::get_if<auth::Handle>(&value->data);
    return handle != nullptr && handle->kind == foc::handle_game_object && handle->id == id;
}
bool one_fault(const std::optional<auth::ServiceReport>& report) { return report && report->diagnostics.size() == 1; }

void nearest_field_cases() {
    FieldWorld fixture;
    if (!fixture.start()) return;
    const auto source = object_handle(probe);
    auto report = fixture.call("NearestDefault", {source});
    expect(report && report->diagnostics.empty() && is_object(fixture.global("found"), asteroid_near),
        "SF: the default kinds answer the nearest field, the first listed on a tie");
    report = fixture.call("Nearest", {source, text("Nebula")});
    expect(report && is_object(fixture.global("found"), nebula_mid), "SF: a kind restricts the search");
    report = fixture.call("Nearest", {source, text("ion_storm")});
    expect(report && is_object(fixture.global("found"), storm_far), "SF: kind names are not case sensitive");
    report = fixture.call("Nearest", {source, text("Nebula | Ion_Storm")});
    expect(report && is_object(fixture.global("found"), nebula_mid), "SF: kinds join with a bar");
    report = fixture.call("Nearest", {source, text("Static")});
    expect(report && report->diagnostics.empty() && is_nil(fixture.global("found")),
        "SF: a known non-field kind selects nothing and answers nil");
    report = fixture.call("Nearest", {foc::detail::position_handle(eawr::script::numeric::LuaNumber(-950), eawr::script::numeric::LuaNumber(0)),
        text("All")});
    expect(report && is_object(fixture.global("found"), storm_far), "SF: a position is a source");
    // A destroyed field no longer answers.
    auto& units = fixture.world.view->units;
    units.erase(std::remove_if(units.begin(), units.end(),
        [](const foc::detail::ViewUnit& row) { return row.id == asteroid_near || row.id == asteroid_tie; }), units.end());
    report = fixture.call("Nearest", {source, text("Asteroid")});
    expect(report && is_nil(fixture.global("found")), "SF: no live field of the kind is nil");
}

void layer_and_range_cases() {
    FieldWorld fixture;
    if (!fixture.start()) return;
    const auto source = object_handle(probe);
    // A hidden script-held row is no map object: even exactly at the source it is not returned (static-object layer only).
    FieldWorld::place(fixture.world, hidden_field, asteroid_type, 0, 0);
    fixture.world.view->script_objects = 1;
    auto report = fixture.call("Nearest", {source, text("Asteroid")});
    expect(report && report->diagnostics.empty() && is_object(fixture.global("found"), asteroid_near),
        "SF: a hidden script-held row is not a candidate");
    // A far valid source: the squared distance exceeds the Q24 range of a squared value, and the nearest field is still found.
    FieldWorld::place(fixture.world, far_field, asteroid_type, 700000, 0);
    fixture.world.view->script_objects = 0;
    fixture.world.view->units.erase(std::remove_if(fixture.world.view->units.begin(), fixture.world.view->units.end(),
        [](const foc::detail::ViewUnit& row) { return row.id != far_field; }), fixture.world.view->units.end());
    const auto far_source = foc::detail::position_handle(eawr::script::numeric::LuaNumber(-800000), eawr::script::numeric::LuaNumber(0));
    report = fixture.call("Nearest", {far_source, text("Asteroid")});
    expect(report && report->diagnostics.empty() && is_object(fixture.global("found"), far_field),
        "SF: a field 1.5 million units away is still the nearest field (no overflow)");
}

void error_cases() {
    FieldWorld fixture;
    if (!fixture.start()) return;
    const auto source = object_handle(probe);
    expect(one_fault(fixture.call("NoArguments", {})), "SF: no argument is a script error");
    expect(one_fault(fixture.call("ThreeArguments", {source})), "SF: three arguments are a script error");
    expect(one_fault(fixture.call("Nearest", {source, text("Comet")})), "SF: an unknown field type is a script error");
    expect(one_fault(fixture.call("Nearest", {source, auth::Value{eawr::script::numeric::LuaNumber(3)}})),
        "SF: a non-string kind is a script error");
    expect(one_fault(fixture.call("Nearest", {text("nowhere"), text("Nebula")})), "SF: a source without a position is a script error");
    fixture.world.host->setup.domain = eawr::sim::tactical::BattleDomain::land;
    expect(one_fault(fixture.call("NearestDefault", {source})), "SF: outside space mode is a script error");
}

} // namespace

void space_field_bindings() {
    nearest_field_cases();
    layer_and_range_cases();
    error_cases();
}

} // namespace foc_contract
