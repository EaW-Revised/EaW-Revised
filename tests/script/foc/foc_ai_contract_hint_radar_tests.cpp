// Contracts of the battle hint lookups and radar blip calls (BHR rules; docs/behaviour/battle-hint-radar-lua.md):
// Find_Hint, Find_All_Objects_With_Hint, Add_Radar_Blip and Remove_Radar_Blip of a tactical script. The world is the
// synthetic contract fixture; the production bindings run on it.
#include "../../support/env.hpp"
#include "eawr/platform/story_request.hpp"
#include "foc_ai_contract_fixtures.hpp"
#include "tactical_ai_world.hpp"
#include "tactical_ai_internal.hpp"
#include "eawr/platform/sim_workers.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace foc_contract {

namespace {

constexpr tactical::TypeId marker_type = 5;
constexpr tactical::TypeId other_marker_type = 6;
constexpr tactical::TypeId catalog_only_type = 7;

constexpr eawr::sim::EntityId marker_a = 40;
constexpr eawr::sim::EntityId marker_b = 41;
constexpr eawr::sim::EntityId marker_c = 42;
constexpr eawr::sim::EntityId other_marker = 43;
constexpr eawr::sim::EntityId gone_marker = 44; // listed as a hint object, not live in the view

foc::AiHintObject entry(const tactical::TypeId type, std::string hint, const eawr::sim::EntityId entity) {
    foc::AiHintObject object;
    object.type = type;
    object.hint = std::move(hint);
    object.entity = entity;
    return object;
}

struct HintWorld {
    World world;
    std::unique_ptr<auth::ScriptScheduler> scripts;
    std::uint64_t sequence{};

    HintWorld() {
        for (const auto& [id, name] : {std::pair{marker_type, "MARKER_GENERIC"}, std::pair{other_marker_type, "MARKER_OTHER"}}) {
            foc::AiType type;
            type.type_id = id;
            type.name = name; // upper case, as the host keys its names
            world.host->setup.content.types.push_back(type);
        }
        world.host->types.clear();
        world.host->types_by_name.clear();
        for (const foc::AiType& entry : world.host->setup.content.types) {
            world.host->types.emplace(entry.type_id, &entry);
            world.host->types_by_name.emplace(entry.name, &entry);
        }
        using Names = std::vector<std::pair<std::string, tactical::TypeId>>;
        world.host->setup.content.catalog_types = std::make_shared<const Names>(Names{{"CATALOG_ONLY", catalog_only_type}});
        for (const auto& [id, type] : {std::pair{marker_a, marker_type}, std::pair{marker_b, marker_type},
                 std::pair{marker_c, marker_type}, std::pair{other_marker, other_marker_type}}) {
            ai::ViewUnit row;
            row.id = id;
            row.type = type;
            row.owner = 1;
            row.visible_to = 3;
            world.view->units.push_back(row);
        }
        world.host->setup.hint_objects_hosted = true;
        // Creation order: A (dest0), B (dest1), C (dest0 again), the other type (dest0), a dead one (dest0).
        world.host->setup.hint_objects = {
            entry(marker_type, "dest0", marker_a), entry(marker_type, "Dest1", marker_b), entry(marker_type, "DEST0", marker_c),
            entry(other_marker_type, "dest0", other_marker), entry(marker_type, "dest0", gone_marker)};
    }
    bool start() {
        auth::ModuleManifest manifest;
        const auto added = manifest.add("HINT.LUA", R"LUA(
            function Hint(a, b) found = Find_Hint(a, b) end
            function First(name) found = Find_First_Object(name) end
            function Key(o) Set_Cinematic_Camera_Key(o, 0, 0, 0, 0, o, 0, 0) end
            function KeyAt(p, o) Set_Cinematic_Camera_Key(p, 0, 0, 0, 0, o, 0, 0) end
            function AimAt(p, o) Transition_Cinematic_Target_Key(p, 2, 0, 0, 0, 0, o, 0, 0) end
            function HintType(name) found = Find_Hint(Find_Object_Type(name), 'dest1') end
            function HintNone() Find_Hint() end
            function HintNumber() Find_Hint(5) end
            function All(hint) list = Find_All_Objects_With_Hint(hint) count = table.getn(list) first = list[1] second = list[2] third = list[3] end
            function OfType(a) list = Find_All_Objects_Of_Type(a) count = table.getn(list) first = list[1] second = list[2] third = list[3] fourth = list[4] end
            function OfTypeOwned(a, b) list = Find_All_Objects_Of_Type(a, b) count = table.getn(list) first = list[1] second = list[2] third = list[3] fourth = list[4] end
            function AllNone() Find_All_Objects_With_Hint() end
            function AllTwo() Find_All_Objects_With_Hint('a', 'b') end
            function AllNumber() Find_All_Objects_With_Hint(5) end
            function Blip(a, b) Add_Radar_Blip(a, b) done = true end
            function BlipOne(a) Add_Radar_Blip(a) end
            function Unblip(a) Remove_Radar_Blip(a) done = true end
            function UnblipNone() Remove_Radar_Blip() end
            function UnblipTwo() Remove_Radar_Blip('a', 'b') end
            function Land(u, m) u.Teleport_And_Face(m) end
            function OwnHint(o) answer = 'unset' answer = o.Get_Hint() end
        )LUA");
        expect(added.has_value(), "BHR: script fixture loads");
        auto created = auth::ScriptScheduler::create({}, std::move(manifest));
        expect(created.has_value(), "BHR: scheduler starts");
        if (!added || !created) return false;
        scripts = std::make_unique<auth::ScriptScheduler>(std::move(created.value()));
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(*scripts, world.host, errors);
        foc::tactical_ai_detail::register_methods(*scripts, world.host, errors);
        foc::tactical_ai_detail::register_battle_object_bindings(*scripts, world.host, errors);
        foc::tactical_ai_detail::register_tactical_presentation(*scripts, world.host, errors);
        expect(errors.empty(), "BHR: production bindings register");
        expect(scripts->create_instance(1, "HINT.LUA").has_value(), "BHR: a script instance");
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
        expect(event.name == name && scripts->submit_event(std::move(event)).has_value(), "BHR: call queues");
        const eawr::sim::InlineExecutor executor;
        auto report = scripts->service(executor);
        expect(report.has_value(), "BHR: call services");
        if (!report) return std::nullopt;
        const auto& removed = report.value().removed_instances;
        if (std::find(removed.begin(), removed.end(), instance) != removed.end())
            expect(scripts->create_instance(++instance, "HINT.LUA").has_value(), "BHR: a fresh script instance");
        return std::move(report.value());
    }
    std::optional<auth::Value> global(const std::string& name) {
        const auto value = scripts->read_global(instance, name);
        return value && value.value() ? std::optional<auth::Value>(*value.value()) : std::nullopt;
    }
};

auth::Value text(const std::string& value) { return auth::Value::text(value); }
auth::Value number(const int value) { return foc::detail::number(eawr::script::numeric::LuaNumber(value)); }
auth::Value type_handle(const tactical::TypeId id) { return auth::Value{auth::Handle{foc::handle_type, id}}; }
auth::Value object_handle(const eawr::sim::EntityId id) { return auth::Value{auth::Handle{foc::handle_game_object, id}}; }

bool is_nil(const std::optional<auth::Value>& value) { return value && std::holds_alternative<std::monostate>(value->data); }
bool is_object(const std::optional<auth::Value>& value, const eawr::sim::EntityId id) {
    if (!value) return false;
    const auto* handle = std::get_if<auth::Handle>(&value->data);
    return handle != nullptr && handle->kind == foc::handle_game_object && handle->id == id;
}
bool is_count(const std::optional<auth::Value>& value, const int expected) {
    if (!value) return false;
    const auto* count = std::get_if<eawr::script::numeric::LuaNumber>(&value->data);
    return count != nullptr && *count == eawr::script::numeric::LuaNumber(expected);
}
bool one_fault(const std::optional<auth::ServiceReport>& report) { return report && report->diagnostics.size() == 1; }

void find_hint_cases() {
    HintWorld fixture;
    if (!fixture.start()) return;
    // A type and a hint: the first live object of that original type whose hint matches without case.
    auto report = fixture.call("Hint", {text("Marker_Generic"), text("DEST0")});
    expect(report && report->diagnostics.empty() && is_object(fixture.global("found"), marker_a),
        "BHR: Find_Hint answers the first object of the type with the hint, in creation order, without case");
    report = fixture.call("Hint", {text("MARKER_GENERIC"), text("dest1")});
    expect(report && is_object(fixture.global("found"), marker_b), "BHR: the hint picks the matching object, not the first");
    report = fixture.call("Hint", {type_handle(other_marker_type), text("dest0")});
    expect(report && is_object(fixture.global("found"), other_marker), "BHR: a type handle names the type as well");
    report = fixture.call("HintType", {text("MARKER_GENERIC")});
    expect(report && report->diagnostics.empty() && is_object(fixture.global("found"), marker_b),
        "BHR: Find_Object_Type feeds Find_Hint");
    // Without a hint string (or an empty one) the first object of the type answers.
    report = fixture.call("Hint", {text("MARKER_GENERIC")});
    expect(report && is_object(fixture.global("found"), marker_a), "BHR: no hint string answers the first object of the type");
    report = fixture.call("Hint", {text("MARKER_GENERIC"), text("")});
    expect(report && is_object(fixture.global("found"), marker_a), "BHR: an empty hint string matches any hint");
    // Nothing matches: nil, no error.
    report = fixture.call("Hint", {text("MARKER_GENERIC"), text("nowhere")});
    expect(report && report->diagnostics.empty() && is_nil(fixture.global("found")), "BHR: an unmatched hint answers nil");
    report = fixture.call("Hint", {text("CATALOG_ONLY")});
    expect(report && report->diagnostics.empty() && is_nil(fixture.global("found")),
        "BHR: a registered type with no hint object answers nil");
    report = fixture.call("Hint", {text("MARKER_OTHER"), text("dest1")});
    expect(report && is_nil(fixture.global("found")), "BHR: the hint must belong to an object of the asked type");
    // A non-string second argument counts as no hint string.
    report = fixture.call("Hint", {text("MARKER_GENERIC"), number(3)});
    expect(report && report->diagnostics.empty() && is_object(fixture.global("found"), marker_a),
        "BHR: a non-string second argument is ignored");
    // Errors: no argument, a wrong first argument, an unresolved name.
    expect(one_fault(fixture.call("HintNone", {})), "BHR: Find_Hint with no argument is a script error");
    expect(one_fault(fixture.call("HintNumber", {})), "BHR: Find_Hint with a number is a script error");
    expect(one_fault(fixture.call("Hint", {text("NO_SUCH_TYPE"), text("dest0")})),
        "BHR: an unknown type name is a script error");
    // The lookup follows the live objects.
    auto& units = fixture.world.view->units;
    units.erase(std::remove_if(units.begin(), units.end(),
        [](const foc::detail::ViewUnit& row) { return row.id == marker_a; }), units.end());
    report = fixture.call("Hint", {text("MARKER_GENERIC"), text("dest0")});
    expect(report && is_object(fixture.global("found"), marker_c), "BHR: a destroyed object no longer answers");
}

bool is_text(const std::optional<auth::Value>& value, const std::string& expected) {
    if (!value) return false;
    const auto* found = foc::detail::as_text(*value);
    return found != nullptr && *found == expected;
}

void get_hint_cases() {
    HintWorld fixture;
    if (!fixture.start()) return;
    auto report = fixture.call("OwnHint", {object_handle(marker_b)});
    expect(report && report->diagnostics.empty() && is_text(fixture.global("answer"), "Dest1"),
        "BHR-11: Get_Hint answers the object's hint as the map stores it");
    fixture.world.host->setup.hint_objects[2].hint.clear();
    report = fixture.call("OwnHint", {object_handle(marker_c)});
    expect(report && report->diagnostics.empty() && is_text(fixture.global("answer"), ""),
        "BHR-11: a hint object without a stored string answers an empty one");
    fixture.world.host->setup.hint_objects.erase(fixture.world.host->setup.hint_objects.begin() + 3);
    report = fixture.call("OwnHint", {object_handle(other_marker)});
    expect(one_fault(report) && report->diagnostics.front().code == auth::codes::unsupported_api
            && report->removed_instances.empty() && is_nil(fixture.global("answer")),
        "BHR-11: an object without hint data answers nothing with a note, and the script goes on");
    report = fixture.call("OwnHint", {object_handle(gone_marker)});
    expect(report && report->diagnostics.empty() && is_nil(fixture.global("answer")), "BHR-11: a dead object answers nothing");
}

void find_all_cases() {
    HintWorld fixture;
    if (!fixture.start()) return;
    // Every live object with the hint, whatever its type, without case; the dead one is skipped.
    auto report = fixture.call("All", {text("Dest0")});
    expect(report && report->diagnostics.empty() && is_count(fixture.global("count"), 3),
        "BHR: Find_All_Objects_With_Hint lists every live object with the hint, any type");
    expect(is_object(fixture.global("first"), marker_a) && is_object(fixture.global("second"), marker_c)
            && is_object(fixture.global("third"), other_marker),
        "BHR: the table keeps creation order");
    report = fixture.call("All", {text("dest1")});
    expect(report && is_count(fixture.global("count"), 1), "BHR: a single match");
    report = fixture.call("All", {text("nowhere")});
    expect(report && report->diagnostics.empty() && is_count(fixture.global("count"), 0), "BHR: no match is an empty table");
    report = fixture.call("All", {text("")});
    expect(report && is_count(fixture.global("count"), 0), "BHR: the empty hint matches nothing here");
    expect(one_fault(fixture.call("AllNone", {})), "BHR: no argument is a script error");
    expect(one_fault(fixture.call("AllTwo", {})), "BHR: two arguments are a script error");
    expect(one_fault(fixture.call("AllNumber", {})), "BHR: a non-string argument is a script error");
    // A battle without hint objects: nil and an empty table.
    fixture.world.host->setup.hint_objects.clear();
    // Map hint objects not hosted: the same answers, but never silent.
    fixture.world.host->setup.hint_objects_hosted = false;
    report = fixture.call("All", {text("dest0")});
    expect(report && report->diagnostics.size() == 1 && report->diagnostics.front().code == auth::codes::unsupported_api
            && is_count(fixture.global("count"), 0), "BHR: unhosted map hints note per call (Find_All_Objects_With_Hint)");
    report = fixture.call("Hint", {text("MARKER_GENERIC")});
    expect(report && report->diagnostics.size() == 1 && report->diagnostics.front().code == auth::codes::unsupported_api
            && is_nil(fixture.global("found")), "BHR: unhosted map hints note per call (Find_Hint)");
    fixture.world.host->setup.hint_objects_hosted = true;
    report = fixture.call("All", {text("dest0")});
    expect(report && report->diagnostics.empty() && is_count(fixture.global("count"), 0), "BHR: no hint objects, empty table");
    report = fixture.call("Hint", {text("MARKER_GENERIC"), text("dest0")});
    expect(report && report->diagnostics.empty() && is_nil(fixture.global("found")), "BHR: no hint objects, nil");
}

// A map hint object is a hidden view row (hint_object_namespace), not a unit of the world: the lookups reach it, a scan does not.
// The rows come from the production builder (the engine's constructor path), not from the test.
void map_hint_row_cases() {
    HintWorld fixture;
    if (!fixture.start()) return;
    constexpr auto first = foc::hint_object_namespace | 1U;
    constexpr auto second = foc::hint_object_namespace | 2U;
    constexpr auto no_position = foc::hint_object_namespace | 3U;
    constexpr eawr::sim::EntityId placed_unit = 41; // a physical object that carries a hint: no row
    auto at = [](const int x, foc::AiHintObject object) {
        object.position = eawr::sim::math::Vec3{eawr::sim::math::Fixed::from_integer(x).value(), {}, {}};
        return object;
    };
    fixture.world.host->setup.hint_objects = {at(7, entry(marker_type, "patrol0", first)),
        at(9, entry(other_marker_type, "Patrol0", second)), entry(marker_type, "nowhere", no_position),
        entry(other_marker_type, "patrol0", placed_unit)};
    const eawr::sim::math::Quat marker_facing{{}, {}, eawr::sim::math::Fixed::from_raw(11863283), eawr::sim::math::Fixed::from_raw(11863283)};
    fixture.world.host->setup.hint_objects[0].rotation = marker_facing;
    const auto units_before = fixture.world.view->units.size();
    fixture.world.view->hint_rows = foc::detail::build_hint_rows(fixture.world.host->setup);
    expect(fixture.world.view->hint_rows && fixture.world.view->hint_rows->size() == 2,
        "BHR-01: only hint objects with a position become rows (a physical object or an entry without a position has none)");
    expect(fixture.world.view->units.size() == units_before && fixture.world.view->find(first) != nullptr
            && fixture.world.view->find(second) != nullptr && fixture.world.view->find(no_position) == nullptr
            && fixture.world.view->find(foc::hint_object_namespace | 4U) == nullptr,
        "BHR-01: a lookup by reference reaches the hint rows only");
    const auto* row = fixture.world.view->find(first);
    expect(row != nullptr && row->owner == 0 && row->visible_to == ~std::uint64_t{} && row->ai_excluded
            && row->position.x == eawr::sim::math::Fixed::from_integer(7).value(),
        "BHR-01: a row stands where the map puts it, owned by no player (id 0), visible, kept out of AI selection");
    auto report = fixture.call("Hint", {text("MARKER_GENERIC"), text("PATROL0")});
    expect(report && report->diagnostics.empty() && is_object(fixture.global("found"), first),
        "BHR-02: Find_Hint answers a map hint object by type and hint without case");
    report = fixture.call("Hint", {text("MARKER_OTHER")});
    expect(report && is_object(fixture.global("found"), second), "BHR-02: no hint string answers the first map object of the type");
    report = fixture.call("All", {text("patrol0")});
    expect(report && report->diagnostics.empty() && is_count(fixture.global("count"), 3)
            && is_object(fixture.global("first"), first) && is_object(fixture.global("second"), second)
            && is_object(fixture.global("third"), placed_unit),
        "BHR-03: Find_All_Objects_With_Hint lists rows and live physical objects together in list order");
    // A row is the object: without it the entry no longer answers.
    fixture.world.view->hint_rows.reset();
    report = fixture.call("All", {text("patrol0")});
    expect(report && is_count(fixture.global("count"), 1) && is_object(fixture.global("first"), placed_unit),
        "BHR-01: a hint entry without its row answers nothing");

    // A marker is never an order's target object: movement-style destinations use its point, and any order that names it
    // as the unit or the target is refused with a diagnostic.
    fixture.world.view->hint_rows = foc::detail::build_hint_rows(fixture.world.host->setup);
    foc::detail::ViewUnit mover;
    mover.id = marker_a;
    const auto destination = foc::detail::unit_destination(*fixture.world.host, mover, object_handle(first), true, false);
    expect(destination && destination->object == 0
            && destination->position.x == eawr::sim::math::Fixed::from_integer(7).value(),
        "BHR-01: an order aimed at a marker goes to its point, not to an unknown object");
    const auto live = foc::detail::unit_destination(*fixture.world.host, mover, object_handle(marker_b), true, false);
    expect(live && live->object == marker_b, "BHR-01: a physical object stays an order's target object");
    const auto refuse = [](const eawr::sim::EntityId id) {
        auth::ScriptCommand command;
        command.verb = std::string(foc::verb_despawn);
        command.arguments = {number(1), object_handle(id)};
        return foc::tactical_ai_detail::translate_order(command);
    };
    const auto refused = refuse(first);
    expect(!refused && refused.error().code == auth::codes::command_unroutable,
        "BHR-01: an order that names a marker is refused with a diagnostic, never skipped silently");
    expect(static_cast<bool>(refuse(marker_b)), "BHR-01: the same order on a physical object translates");
    {
        // TL-22: Hyperspace_Away carries the keep-link flag and its unit flies out; Despawn's leaves at once.
        auth::ScriptCommand away;
        away.verb = std::string(foc::verb_despawn);
        away.arguments = {number(1), object_handle(marker_b), auth::Value{true}};
        const auto flown = foc::tactical_ai_detail::translate_order(away);
        const auto removed = refuse(marker_b);
        const auto* flight = flown ? std::get_if<eawr::sim::tactical::ScriptDespawnPayload>(&flown.value().payload) : nullptr;
        const auto* despawn = removed ? std::get_if<eawr::sim::tactical::ScriptDespawnPayload>(&removed.value().payload) : nullptr;
        expect(flight != nullptr && flight->flight && flight->keep_link && despawn != nullptr && !despawn->flight && !despawn->keep_link,
            "TL-22: Hyperspace_Away orders a flight out, Despawn an immediate removal");
    }

    // TL-10: Teleport_And_Face onto a marker goes to the marker's point and takes the facing the map placed it with, as a point
    // teleport that carries the facing; onto a physical object it stays the object teleport.
    report = fixture.call("Land", {object_handle(marker_a), object_handle(first)});
    std::optional<tactical::ScriptTeleportPositionPayload> landed;
    if (report && report->commands.size() == 1 && report->commands.front().verb == foc::verb_teleport_position)
        if (const auto translated = foc::tactical_ai_detail::translate_order(report->commands.front()))
            if (const auto* payload = std::get_if<tactical::ScriptTeleportPositionPayload>(&translated.value().payload)) landed = *payload;
    expect(report && report->diagnostics.empty() && landed && landed->position.x == eawr::sim::math::Fixed::from_integer(7).value()
            && landed->facing == marker_facing,
        "TL-10: Teleport_And_Face onto a marker lands on its point with the marker's facing");
    report = fixture.call("Land", {object_handle(marker_a), object_handle(marker_b)});
    expect(report && report->diagnostics.empty() && report->commands.size() == 1
            && report->commands.front().verb == foc::verb_teleport_and_face,
        "TL-10: Teleport_And_Face onto a physical object stays the object teleport");

    // BHR-07: a map object that is no unit (a backdrop planet) is a row too. Find_First_Object finds it by type after the units;
    // the hint lookups never see it.
    constexpr auto backdrop = foc::map_object_namespace | 1U;
    fixture.world.host->setup.map_objects = {at(-300, entry(catalog_only_type, "", backdrop))};
    fixture.world.view->hint_rows = foc::detail::build_hint_rows(fixture.world.host->setup);
    const auto* planet = fixture.world.view->find(backdrop);
    expect(planet != nullptr && planet->owner == 0 && planet->position.x == eawr::sim::math::Fixed::from_integer(-300).value()
            && fixture.world.view->find(first) != nullptr,
        "BHR-07: a map object row stands where the map puts it, beside the hint rows");
    report = fixture.call("First", {text("CATALOG_ONLY")});
    expect(report && report->diagnostics.empty() && is_object(fixture.global("found"), backdrop),
        "BHR-07: Find_First_Object finds a map object that is no unit by its type");
    report = fixture.call("First", {text("MARKER_GENERIC")});
    expect(report && report->diagnostics.empty() && is_object(fixture.global("found"), marker_c),
        "BHR-07, RGC-113: a unit of the type comes before the map rows, the newest unit first");
    report = fixture.call("Hint", {text("CATALOG_ONLY")});
    expect(report && report->diagnostics.empty() && is_nil(fixture.global("found")), "BHR-07: Find_Hint does not see a map object");
    report = fixture.call("All", {text("")});
    expect(report && report->diagnostics.empty() && is_count(fixture.global("count"), 0),
        "BHR-07: Find_All_Objects_With_Hint does not see a map object");

    // BHR-08, RGC-113: the original's markers are ordinary battle objects, so a type scan lists them. Newest first: the units,
    // then the older map rows by descending reference whatever order the setup listed them; never to a player filter.
    report = fixture.call("OfType", {text("MARKER_GENERIC")});
    expect(report && report->diagnostics.empty() && is_count(fixture.global("count"), 4) && is_object(fixture.global("first"), marker_c)
            && is_object(fixture.global("second"), marker_b) && is_object(fixture.global("third"), marker_a)
            && is_object(fixture.global("fourth"), first),
        "BHR-08: Find_All_Objects_Of_Type lists a marker row after the units of its type");
    report = fixture.call("OfType", {text("MARKER_OTHER")});
    expect(report && is_count(fixture.global("count"), 2) && is_object(fixture.global("first"), other_marker)
            && is_object(fixture.global("second"), second),
        "BHR-08: a second marker type lists its unit and its row");
    report = fixture.call("OfType", {text("CATALOG_ONLY")});
    expect(report && report->diagnostics.empty() && is_count(fixture.global("count"), 1) && is_object(fixture.global("first"), backdrop),
        "BHR-08: a type only a map object has answers that map object (a backdrop)");
    report = fixture.call("OfTypeOwned", {text("MARKER_GENERIC"), auth::Value{auth::Handle{foc::handle_player, 1}}});
    expect(report && report->diagnostics.empty() && is_count(fixture.global("count"), 3) && is_object(fixture.global("first"), marker_c)
            && is_object(fixture.global("third"), marker_a) && !is_object(fixture.global("fourth"), first),
        "BHR-08: a player filter keeps only the player's units (a marker row has no owner)");
    // The order is the references' (map record order), not the order the setup listed the entries in.
    std::reverse(fixture.world.host->setup.hint_objects.begin(), fixture.world.host->setup.hint_objects.end());
    fixture.world.host->setup.map_objects.push_back(at(5, entry(catalog_only_type, "", backdrop + 1U)));
    fixture.world.view->hint_rows = foc::detail::build_hint_rows(fixture.world.host->setup);
    report = fixture.call("OfType", {text("CATALOG_ONLY")});
    expect(report && is_count(fixture.global("count"), 2) && is_object(fixture.global("first"), backdrop + 1U)
            && is_object(fixture.global("second"), backdrop),
        "BHR-08: two rows of one type answer newest first");
    report = fixture.call("OfType", {text("MARKER_GENERIC")});
    expect(report && is_count(fixture.global("count"), 4) && is_object(fixture.global("fourth"), first),
        "BHR-08: the hint rows answer the same whatever order the setup lists them");
    const auto kept_rows = fixture.world.view->hint_rows;
    fixture.world.view->hint_rows.reset();
    report = fixture.call("OfType", {text("MARKER_GENERIC")});
    expect(report && is_count(fixture.global("count"), 3), "BHR-08: a battle without rows lists its units only, as before");
    fixture.world.view->hint_rows = kept_rows;

    // TSC-06: a key attached to a marker row stands at the marker, unattached (no unit draws a marker for the camera to follow).
    std::optional<eawr::platform::StoryRequest> key;
    report = fixture.call("Key", {object_handle(first)});
    if (report) for (const auto& command : report->commands)
        if (const auto request = eawr::platform::parse_story_command(command)) key = *request;
    expect(report && report->diagnostics.empty() && key && key->kind == eawr::platform::StoryRequestKind::camera_key && !key->object
            && std::abs(key->position[0] - 7.0) < 1e-4,
        "TSC-06: a key on a map marker stands at the marker's position, unattached");
    const auto origin = foc::detail::position_handle(eawr::script::numeric::LuaNumber(0), eawr::script::numeric::LuaNumber(0));
    for (const char* call : {"KeyAt", "AimAt"}) {
        key.reset();
        report = fixture.call(call, {origin, object_handle(first)});
        if (report) for (const auto& command : report->commands)
            if (const auto request = eawr::platform::parse_story_command(command)) key = *request;
        expect(report && report->diagnostics.empty() && key && !key->object && std::abs(key->position[0] - 7.0) < 1e-4,
            std::string("TSC-06: ") + call + " with a position elsewhere and a map marker stands at the marker, not at the position");
    }
    key.reset();
    report = fixture.call("Key", {object_handle(marker_b)});
    if (report) for (const auto& command : report->commands)
        if (const auto request = eawr::platform::parse_story_command(command)) key = *request;
    expect(report && key && key->object && *key->object == marker_b, "TSC-06: a key on a unit stays attached to it");
}

void radar_blip_cases() {
    HintWorld fixture;
    if (!fixture.start()) return;
    // OPC-11: the accepted forms stage one presentation request (the call name, the blip name, the position as raw fixed-point integers,
    // the object ID or "-") and the script goes on; nothing reaches the world.
    const auto staged = [](const std::optional<auth::ServiceReport>& report, const std::vector<std::string>& words) {
        if (!report || !report->diagnostics.empty() || report->commands.size() != 1) return false;
        const auto& command = report->commands.front();
        if (command.verb != foc::verb_presentation_call || command.arguments.size() != words.size()) return false;
        for (std::size_t at = 0; at < words.size(); ++at) {
            const auto* word = std::get_if<std::string>(&command.arguments[at].data);
            if (word == nullptr || *word != words[at]) return false;
        }
        return true;
    };
    const auto raw = [](const int whole) { return std::to_string(std::int64_t{whole} * (std::int64_t{1} << eawr::sim::math::Fixed::fractional_bits)); };
    auto report = fixture.call("Blip", {object_handle(marker_b), text("beacon")});
    expect(report && report->commands.size() == 1 && report->commands.front().verb == foc::verb_presentation_call
            && report->diagnostics.empty(), "BHR-04/05: Add_Radar_Blip on an object stages one presentation request");
    expect(fixture.global("done").has_value() && !is_nil(fixture.global("done")), "BHR-04/05: the script continues after Add_Radar_Blip");
    report = fixture.call("Blip", {foc::detail::position_handle(eawr::script::numeric::LuaNumber(3), eawr::script::numeric::LuaNumber(4)), text("beacon")});
    expect(staged(report, {"Add_Radar_Blip", "beacon", raw(3), raw(4), raw(0), "-"}),
        "BHR-04/05: Add_Radar_Blip on a position stages the name, the raw position and no object");
    expect(one_fault(fixture.call("Blip", {auth::Value{auth::Handle{foc::handle_type, 1}}, text("beacon")})),
        "BHR-04/05: Add_Radar_Blip with a planet-style argument (galactic form, not covered) is a script error");
    report = fixture.call("Unblip", {text("beacon")});
    expect(staged(report, {"Remove_Radar_Blip", "beacon"}), "BHR-04/05: Remove_Radar_Blip by name stages one presentation request");
    // Errors the original reports.
    expect(one_fault(fixture.call("BlipOne", {object_handle(marker_b)})), "BHR-04/05: Add_Radar_Blip with one argument is a script error");
    expect(one_fault(fixture.call("Blip", {text("nowhere"), text("beacon")})),
        "BHR-04/05: Add_Radar_Blip without a deducible position is a script error");
    expect(one_fault(fixture.call("Blip", {object_handle(marker_b), number(4)})),
        "BHR-04/05: Add_Radar_Blip with a non-string name is a script error");
    expect(one_fault(fixture.call("UnblipNone", {})), "BHR-04/05: Remove_Radar_Blip with no argument is a script error");
    expect(one_fault(fixture.call("UnblipTwo", {})), "BHR-04/05: Remove_Radar_Blip with two arguments is a script error");
    expect(one_fault(fixture.call("Unblip", {number(4)})), "BHR-04/05: Remove_Radar_Blip with a non-string name is a script error");

    // OPC-11: a galactic plan host has no battle radar. It checks the arguments, stages nothing, notes the gap and the script goes on.
    HintWorld galactic;
    if (!galactic.start()) return;
    galactic.world.host->ai_world = std::make_shared<ModeWorld>();
    const auto noted = [](const std::optional<auth::ServiceReport>& report) {
        return report && report->commands.empty() && report->diagnostics.size() == 1
            && report->diagnostics.front().code == auth::codes::unsupported_api;
    };
    expect(noted(galactic.call("Blip", {foc::detail::position_handle(eawr::script::numeric::LuaNumber(3), eawr::script::numeric::LuaNumber(4)), text("beacon")}))
            && galactic.global("done").has_value(),
        "OPC-11: Add_Radar_Blip on a galactic host stages nothing and notes the gap");
    expect(noted(galactic.call("Unblip", {text("beacon")})),
        "OPC-11: Remove_Radar_Blip on a galactic host stages nothing and notes the gap");
    expect(one_fault(galactic.call("BlipOne", {object_handle(marker_b)})),
        "OPC-11: the galactic form still checks its arguments");
}

} // namespace

void hint_radar_bindings() {
    find_hint_cases();
    get_hint_cases();
    find_all_cases();
    map_hint_row_cases();
    radar_blip_cases();
}

} // namespace foc_contract
