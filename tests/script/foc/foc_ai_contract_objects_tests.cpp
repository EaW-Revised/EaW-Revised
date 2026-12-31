#include "foc_ai_contract_fixtures.hpp"
#include "tactical_ai_world.hpp"
#include "tactical_ai_internal.hpp"
#include "eawr/script/script_text.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/platform/story_request.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/skirmish/ai.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace foc_contract {


void proximity_contracts() {
    namespace m = eawr::sim::math;
    const auto fixed = [](int value) { return m::Fixed::from_integer(value).value(); };
    auto host = std::make_shared<foc::detail::Host>();
    auto view = std::make_shared<foc::detail::WorldView>();
    view->players = {{1, 1, 0}, {2, 2, 1}, {3, 2, 2}};
    // IDs deliberately disagree with discovery order. Corner is inside the box
    // despite being outside a sphere. Bounds overlap admits an outside centre.
    for (const auto& [id, owner, type, x, y, z] : {
            std::array<int, 6>{10, 1, 100, 0, 0, 0}, {20, 2, 200, 50, 50, 50},
            {30, 3, 200, 60, 0, 0}, {40, 1, 200, 0, 0, 0}, {50, 2, 300, 0, 0, 0},
            {60, 2, 200, 0, 0, 52}, {70, 2, 400, 0, 0, 0}}) {
        foc::detail::ViewUnit unit;
        unit.id = static_cast<sim::EntityId>(id); unit.owner = static_cast<tactical::PlayerId>(owner);
        unit.type = static_cast<tactical::TypeId>(type); unit.position = {fixed(x), fixed(y), fixed(z)};
        view->units.push_back(unit);
    }
    host->view = view;
    foc::AiType bounded;
    bounded.type_id = 200; bounded.name = "BOUNDED";
    bounded.proximity_bounds = std::array{m::Vec3{fixed(-10), {}, {}}, m::Vec3{fixed(10), {}, {}}};
    foc::AiType decoration; decoration.type_id = 400; decoration.name = "DECORATION"; decoration.decoration = true;
    host->types.emplace(200, &bounded); host->types.emplace(400, &decoration);
    const std::string module = R"lua(
count = 0
order = 0
function Setup(origin, player, kind)
    Object = origin
    enemy = player
    local increment = 1
    handler = function(self, nearby)
        if self ~= Object then error('callback argument order') end
        count = count + increment
        order = order * 10 + nearby.Get_Owner().Get_ID()
    end
    if Object.Event_Object_In_Range(handler, 50, player, kind) ~= true then error('registration return') end
end
function Repeat() Object.Service_Wrapper() end
function Cancel()
    Object.Event_Object_In_Range(handler, 50)
    Object.Cancel_Event_Object_In_Range(handler)
    Object.Service_Wrapper()
end
function Mutation()
    Object.Cancel_Event_Object_In_Range(handler)
    local second
    second = function(self, nearby)
        count = count + 100
        self.Cancel_Event_Object_In_Range(second)
    end
    local first
    first = function(self, nearby)
        count = count + 10
        self.Cancel_Event_Object_In_Range(first)
        self.Event_Object_In_Range(second, 50, player, kind)
    end
    Object.Event_Object_In_Range(first, 50)
    Object.Service_Wrapper()
end
function Marker()
    local callback
    callback = function(self, nearby)
        count = count + 1
        self.Cancel_Event_Object_In_Range(callback)
    end
    Object.Event_Object_In_Range(callback, 50)
    Object.Service_Wrapper()
    Object.Service_Wrapper()
end
function Spawn()
    local callback
    callback = function(self, nearby)
        if nearby.Get_Owner().Get_ID() == 1 then
            spawned = true
            self.Cancel_Event_Object_In_Range(callback)
        end
    end
    Object.Event_Object_In_Range(callback, 250)
    Object.Service_Wrapper()
end
function Artillery()
    local far = function(self, enemy) enemies_in_range = true end
    local near = function(self, enemy) enemies_near = true end
    Object.Event_Object_In_Range(far, 1000, enemy)
    Object.Event_Object_In_Range(near, 50, enemy)
    Object.Service_Wrapper()
end
function Coroutine() Create_Thread('Once') end
function Once() Object.Service_Wrapper() end
function Bad() Object.Event_Object_In_Range(123, 50) end
function Escape() GlobalValue.Set('function', handler) end
function Fault()
    local callback
    callback = function(self, nearby)
        self.Cancel_Event_Object_In_Range(callback)
        nearby.Get_Combat_Rating()
    end
    Object.Event_Object_In_Range(callback, 50)
    Object.Service_Wrapper()
end
)lua";
    std::string baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auth::ModuleManifest manifest;
        expect(manifest.add("PROX.LUA", module).has_value(), "L-32: proximity module loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) return;
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
        foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
        expect(errors.empty(), "L-32: engine methods register");
        for (unsigned id : {1U, 2U}) expect(scripts.value().create_instance(id, "PROX.LUA").has_value(), "L-32: isolated instance starts");
        std::uint64_t sequence = 0;
        const auto call = [&](unsigned id, std::string name, auth::ValueList arguments = {}) {
            auth::ScriptEvent event;
            event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, id, sequence++};
            event.target = id; event.kind = auth::ScriptEvent::Kind::call; event.name = std::move(name);
            event.arguments = std::move(arguments);
            expect(scripts.value().submit_event(std::move(event)).has_value(), "L-32: call queues");
        };
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto service = [&] {
            const auto report = scripts.value().service(executor);
            expect(report && report.value().diagnostics.empty(), "L-32: calls have no diagnostic");
        };
        const auto number = [&](unsigned id, const char* name, int expected) {
            const auto value = scripts.value().read_global(id, name);
            expect(value && value.value() && std::get_if<ai::Real>(&value.value()->data) != nullptr &&
                std::get<ai::Real>(value.value()->data) == ai::Real(expected), "L-32: " + std::string(name));
        };
        call(1, "Setup", {foc::detail::handle(foc::handle_game_object, 10), foc::detail::handle(foc::handle_player, 2),
            foc::detail::handle(foc::handle_type, 200)});
        call(2, "Setup", {foc::detail::handle(foc::handle_game_object, 10), foc::detail::handle(foc::handle_type, 200),
            foc::detail::handle(foc::handle_player, 2)});
        service(); number(1, "count", 0);
        call(1, "Repeat"); service(); number(1, "count", 2); number(1, "order", 23); number(2, "count", 0);
        const auto saved = scripts.value().save(executor);
        expect(saved.has_value(), "L-32: retained closure saves");
        if (saved) {
            expect(scripts.value().load(saved.value()).has_value(), "L-32: retained closure restores");
            if (workers == 1) {
                // Save v3 proximity record: object count, handle, generation, handler count.
                std::string prefix;
                const auto append = [&](std::uint64_t value, unsigned width) {
                    for (unsigned byte = 0; byte < width; ++byte)
                        prefix.push_back(static_cast<char>((value >> (8 * byte)) & 0xffU));
                };
                append(1, 4); append(foc::handle_game_object, 4); append(10, 8);
                append(1, 8); append(1, 4);
                std::string corrupt = saved.value();
                const auto record = corrupt.find(prefix);
                expect(record != std::string::npos, "L-32: saved proximity record found");
                if (record != std::string::npos) {
                    const auto before = scripts.value().state_hash();
                    corrupt.replace(record + prefix.size(), 8, 8, '\0');
                    const auto refused = scripts.value().load(corrupt);
                    expect(!refused && refused.error().code == auth::codes::load_rejected &&
                        refused.error().message.find("proximity handler ID") != std::string::npos,
                        "L-32: zero proximity handler ID is rejected");
                    const auto after = scripts.value().state_hash();
                    expect(before && after && before.value() == after.value(),
                        "L-32: rejected proximity save leaves scheduler unchanged");
                }
            }
        }
        call(1, "Repeat"); call(2, "Repeat"); service(); number(1, "count", 4); number(2, "count", 2);
        call(1, "Cancel"); service(); number(1, "count", 4);
        call(2, "Repeat"); service(); number(2, "count", 4);
        call(2, "Coroutine"); service(); number(2, "count", 6);
        call(1, "Mutation"); service(); number(1, "count", 114);
        call(1, "Marker"); service(); number(1, "count", 115);
        call(1, "Spawn"); call(1, "Artillery"); service();
        for (const char* name : {"spawned", "enemies_in_range", "enemies_near"}) {
            const auto value = scripts.value().read_global(1, name);
            expect(value && value.value() && std::get_if<bool>(&value.value()->data) && std::get<bool>(value.value()->data),
                "L-32: stock consumer " + std::string(name));
        }
        call(1, "Bad"); call(1, "Escape");
        const auto rejected = scripts.value().service(executor);
        expect(rejected && rejected.value().diagnostics.size() == 2, "L-32: wrong handler and function escape diagnose");
        if (rejected && rejected.value().diagnostics.size() == 2)
            expect(rejected.value().diagnostics[0].message.find("proximity handler must be a function") != std::string::npos &&
                rejected.value().diagnostics[0].message.find("cross-instance") == std::string::npos,
                "L-32: non-function handler has its own diagnostic");
        call(1, "Fault");
        const auto fault = scripts.value().service(executor);
        expect(fault && fault.value().diagnostics.size() == 1 && fault.value().diagnostics[0].code == auth::codes::missing_api,
            "L-16: proximity callback preserves missing API classification");
        const auto hash = scripts.value().state_hash(executor);
        expect(hash.has_value(), "L-32: state hashes");
        if (hash) { if (baseline.empty()) baseline = hash.value(); else expect(hash.value() == baseline, "L-32: 1/2/4/8 state equality"); }
    }
}


void proximity_carried_contracts() {
    namespace m = eawr::sim::math;
    const auto fixed = [](int value) { return m::Fixed::from_integer(value).value(); };
    auto host = std::make_shared<foc::detail::Host>();
    auto view = std::make_shared<foc::detail::WorldView>();
    view->players = {{1, 1, 0}, {2, 2, 1}};
    const auto row = [&](int id, int owner, int type, int x) {
        foc::detail::ViewUnit unit;
        unit.id = static_cast<sim::EntityId>(id); unit.owner = static_cast<tactical::PlayerId>(owner);
        unit.type = static_cast<tactical::TypeId>(type); unit.position = {fixed(x), {}, {}};
        return unit;
    };
    // 20 carries 30 then 40 (40's company member 45), held far away; 60 carries 50 (held at the origin) then 55 (held
    // where 60 is); 70's type has no Collidable_By_Projectile_Living, so neither it nor its rider 75 comes through it.
    for (const auto& unit : {row(10, 2, 100, 0), row(20, 1, 200, 0), row(60, 1, 200, 1000), row(70, 1, 400, 0)})
        view->units.push_back(unit);
    for (const auto& [id, carrier, company, order, x] : {
            std::array<int, 5>{30, 20, 0, 0, 5000}, {40, 20, 0, 1, 5000}, {45, 20, 40, 0, 5000},
            {50, 60, 0, 0, 0}, {55, 60, 0, 1, 1000}, {75, 70, 0, 0, 5000}}) {
        auto passenger = row(id, 1, 300, x);
        passenger.carrier = static_cast<sim::EntityId>(carrier);
        passenger.company = static_cast<sim::EntityId>(company);
        passenger.carried_order = static_cast<std::uint32_t>(order);
        view->passengers.push_back(passenger);
    }
    host->view = view;
    foc::AiType carrier; carrier.type_id = 200; carrier.name = "CARRIER";
    foc::AiType rider; rider.type_id = 300; rider.name = "RIDER";
    foc::AiType unlisted; unlisted.type_id = 400; unlisted.name = "UNLISTED"; unlisted.proximity_candidate = false;
    host->types.emplace(200, &carrier); host->types.emplace(300, &rider); host->types.emplace(400, &unlisted);
    const std::string module = R"lua(
function Setup(origin, list)
    Object = origin
    names = list
end
function Label(object)
    for index, known in ipairs(names) do if known == object then return tostring(index) end end
    return '?'
end
function Register(origin, range, filter)
    seen = ''
    local handler = function(self, nearby) seen = seen .. Label(nearby) end
    if filter then origin.Event_Object_In_Range(handler, range, filter) else origin.Event_Object_In_Range(handler, range) end
    origin.Service_Wrapper()
    origin.Cancel_Event_Object_In_Range(handler)
end
function First()
    seen = ''
    local handler
    handler = function(self, nearby)
        seen = seen .. Label(nearby)
        self.Cancel_Event_Object_In_Range(handler)
    end
    Object.Event_Object_In_Range(handler, 50)
    Object.Service_Wrapper()
end
)lua";
    auth::ModuleManifest manifest;
    expect(manifest.add("PROXC.LUA", module).has_value(), "L-32b: module loads");
    auth::SessionConfig config; config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) return;
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
    foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
    expect(errors.empty(), "L-32b: engine methods register");
    const auto started = scripts.value().create_instance(1, "PROXC.LUA");
    expect(started.has_value(), "L-32b: instance starts" + (started ? std::string() : ": " + started.error().message));
    std::uint64_t sequence = 0;
    const eawr::platform::ThreadWorkerAdapter executor(1);
    const auto object = [](int id) { return foc::detail::handle(foc::handle_game_object, static_cast<std::uint64_t>(id)); };
    const auto run = [&](std::string name, auth::ValueList arguments, std::optional<std::string> expected, const std::string& label) {
        auth::ScriptEvent event;
        event.key = {scripts.value().completed_tick() + 1, auth::first_simulation_producer, 1, sequence++};
        event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = std::move(name);
        event.arguments = std::move(arguments);
        expect(scripts.value().submit_event(std::move(event)).has_value(), "L-32b: call queues");
        const auto report = scripts.value().service(executor);
        expect(report && report.value().diagnostics.empty(), "L-32b: no diagnostic: " + label);
        if (!expected) return;
        const auto value = scripts.value().read_global(1, "seen");
        const auto* text = value && value.value() ? std::get_if<std::string>(&value.value()->data) : nullptr;
        expect(text != nullptr && *text == *expected,
            "L-32b: " + label + " (expected '" + *expected + "', got " + (text != nullptr ? "'" + *text + "'" : std::string("nil")) + ")");
    };
    // Labels: 1=20, 2=30, 3=40, 4=45, 5=50, 6=55, 7=60, 8=70, 9=75.
    run("Setup", {object(10), auth::Value{auth::ValueList{object(20), object(30), object(40), object(45), object(50), object(55),
        object(60), object(70), object(75)}}}, std::nullopt, "setup");
    run("Register", {object(10), auth::Value::number(ai::Real(50))}, "3215", "carried objects first, last taken in first; a held rider on its own");
    run("Register", {object(10), auth::Value::number(ai::Real(50)), foc::detail::handle(foc::handle_type, 300)}, "325",
        "the type filter alone decides for a carried object");
    run("Register", {object(10), auth::Value::number(ai::Real(50)), foc::detail::handle(foc::handle_type, 200)}, "1",
        "a carrier that passes the type filter without its riders");
    run("Register", {object(10), auth::Value::number(ai::Real(50)), foc::detail::handle(foc::handle_player, 2)}, "",
        "the carrier's player filter excludes its riders");
    run("Register", {object(55), auth::Value::number(ai::Real(50))}, "657", "a rider's own registration delivers it through its carrier");
    run("First", {}, "3", "a cancel during a rider's delivery ends the pass before the carrier");
}

void reveal_all_contracts() {
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    t::TacticalSetup setup;
    setup.players = {{1, 1, 100, 1}, {2, 2, 200, 1}, {3, 1, 300, 1}, {4, 4, 400, 0}};
    setup.units = {{10, 100, 1, {fixed(50), fixed(-50), {}}},
        {20, 200, 2, {fixed(450), fixed(-450), {}}}};
    t::FogRules rules{{}, {}, fixed(100), 6, 6};
    // Partition failure cannot publish partially assigned rows or the persistent hold.
    struct FailingExecutor final : eawr::sim::PartitionExecutor {
        std::size_t worker_count() const noexcept override { return 1; }
        eawr::core::Result<void> execute(std::size_t count, const std::function<void(std::size_t)>& partition) const override {
            for (std::size_t index = 0; index < count / 2; ++index) partition(index);
            return eawr::core::Result<void>::failure(foc::detail::make_error(t::diagnostic_codes::worker_failure, "fixture failure"));
        }
    };
    t::FogCells fog_fixture(rules, setup.players);
    std::vector<std::uint8_t> before, after;
    fog_fixture.append_state(before);
    expect(!fog_fixture.reveal_all(1, FailingExecutor{}), "V-20: reveal reports partition failure");
    fog_fixture.append_state(after);
    expect(before == after, "V-20: failed reveal leaves canonical cells and future holds unchanged");
    expect(fog_fixture.reveal_all(1, eawr::sim::InlineExecutor{}).has_value(), "V-20: reveal succeeds after failure");
    expect(fog_fixture.copied_grid_bytes() == rules.cells_wide, "V-20: whole-map reveal allocates only one row of cell bytes");
    after.clear(); fog_fixture.append_state(after);
    expect(fog_fixture.reveal_all(1, eawr::sim::InlineExecutor{}).has_value(), "V-20: repeated reveal succeeds");
    before.clear(); fog_fixture.append_state(before);
    expect(before == after, "V-20: repeated reveal is idempotent");
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto made = t::TacticalSession::create(setup, {}, {}, {}, rules);
        expect(made.has_value(), "V-20: fog world starts");
        if (!made) return;
        auto host = ai::make_tactical_host();
        host->world = &made.value();
        host->view = foc::detail::build_view(made.value(), *made.value().snapshot());
        auth::ModuleManifest manifest;
        expect(manifest.add("BURN.LUA", "function Firesale(player)\n"
            " local result = FogOfWar.Reveal_All(player, 'extra argument')\n"
            " if result ~= nil then error('expected nil') end\n"
            " continued = true\n"
            "end\n").has_value(), "V-20: narrow firesale continuation module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "V-20: scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "BURN.LUA").has_value(), "V-20: binding registers");
        for (const auto& [tick, recipient] : {std::pair{1U, 2U}, std::pair{2U, 1U}, std::pair{3U, 4U}}) {
            auth::ScriptEvent event;
            event.key = {tick, auth::first_simulation_producer, 1, tick};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Firesale";
            event.arguments = {auth::Value{auth::Handle{foc::handle_player, recipient}}};
            expect(scripts.value().submit_event(std::move(event)).has_value(), "V-20: AI/local/neutral reveal events queue");
        }
        auto linked = auth::ScriptedTacticalSession::create(std::move(made).value(), std::move(scripts).value());
        if (!linked) { expect(false, "V-20: scripted world links"); return; }
        auto& session = linked.value();
        expect(session.register_verb(foc::verb_reveal_all, foc::tactical_ai_detail::translate_order).has_value(),
            "V-20: reveal uses production command router");
        const auto previous_rows = session.world().fog_cells()->value_rows(1);
        std::vector<std::string> hashes;
        for (std::uint64_t tick = 0; tick < 224; ++tick) {
            host->world = &session.world();
            host->view = foc::detail::build_view(session.world(), *session.world().snapshot());
            const auto stepped = session.step(executor);
            expect(stepped.has_value(), "V-20: firesale world steps");
            if (!stepped) return;
            expect(stepped.value().scripts.diagnostics.empty(), "V-20: supported call does not abort its thread");
            for (const auto& input : stepped.value().script_input)
                expect(input.submitted, "V-20: script reveal reaches replay queue");
            hashes.push_back(stepped.value().world.state_sha256);
            const auto* fog = session.world().fog_cells();
            const auto full = [&](std::size_t player, std::uint8_t value) {
                const auto cells = fog->values(player);
                return std::all_of(cells.begin(), cells.end(), [&](std::uint8_t cell) { return cell == value; });
            };
            expect(full(2, 0), "V-20: reveal does not leak to an allied observer");
            if (tick == 0) expect(full(0, 0) && full(1, 0), "V-20: call changes only the next tick");
            if (tick == 1) {
                expect(full(1, 255) && full(0, 0), "V-20: AI reveal leaves the local observer fogged");
                expect((session.world().snapshot()->instances()[0].visible_to & 2U) != 0,
                    "V-20: revealed enemy is present in recipient visibility");
            }
            if (tick >= 2) expect(full(0, 255) && full(1, 255), "V-20: explicit local reveal persists through refresh");
            if (tick >= 3) expect(full(3, 255), "V-20: non-commandable recipient has its own revealed grid");
        }
        expect((*previous_rows[0])[0] == 0, "V-20: previous fog rows remain immutable");
        const auto recorded = session.record();
        expect(recorded.commands.size() == 3, "V-20: AI/local/neutral reveals each record one command");
        const auto encoded = t::write_replay(recorded);
        expect(encoded.has_value(), "V-20: reveal replay encodes");
        if (!encoded) return;
        const auto parsed = t::parse_replay(encoded.value());
        expect(parsed.has_value() && parsed.value().commands == recorded.commands, "V-20: replay preserves recipient and issuer");
        if (!parsed) return;
        auto replayed = t::TacticalSession::from_replay(parsed.value(), {}, {}, {}, rules);
        expect(replayed.has_value(), "V-20: recorded reveals replay without Lua");
        if (!replayed) return;
        for (std::size_t tick = 0; tick < hashes.size(); ++tick) {
            auto stepped = replayed.value().step(executor);
            expect(stepped && stepped.value().state_sha256 == hashes[tick], "V-20: replay reproduces every world hash");
        }
        auto malformed = encoded.value();
        malformed[malformed.size() - 12] = 2; // last command's reserved payload word: 0 reveals, 1 restores, nothing else
        expect(!t::parse_replay(malformed), "V-20: a reveal reserved field beyond 1 is rejected");
        auto invalid = recorded;
        std::get<t::RevealAllPayload>(invalid.commands[0].payload).player = 99;
        expect(!t::write_replay(invalid), "V-20: undeclared recipient is rejected");
        invalid = recorded; invalid.commands[0].units = {10};
        expect(!t::write_replay(invalid), "V-20: reveal with unit orders is rejected");
        if (workers == 1) baseline = hashes;
        else expect(hashes == baseline, "V-20: canonical reveal agrees on 1/2/4/8 workers");
    }
    // Invalid arguments and a non-tactical host retain script errors, never missing-API errors.
    for (const auto& test : {std::pair{true, std::string{}}, std::pair{true, std::string{"nil"}},
            std::pair{true, std::string{"123"}}, std::pair{false, std::string{}}}) {
        auto host = ai::make_tactical_host();
        if (test.first) host->view = std::make_shared<foc::detail::WorldView>();
        auth::ModuleManifest manifest;
        expect(manifest.add("BAD.LUA", "function Check() FogOfWar.Reveal_All(" + test.second + ") end\n").has_value(),
            "V-20: bad-argument module loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) return;
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "BAD.LUA").has_value(), "V-20: bad-argument binding registers");
        auth::ScriptEvent event;
        event.key = {1, auth::first_simulation_producer, 1, 0}; event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        expect(scripts.value().submit_event(std::move(event)).has_value(), "V-20: invalid call queues");
        const auto report = scripts.value().service(eawr::sim::InlineExecutor{});
        expect(report && report.value().commands.empty() && !report.value().diagnostics.empty(), "V-20: invalid call reports and issues no reveal");
        if (report) for (const auto& error : report.value().diagnostics) {
            expect(error.code != auth::codes::missing_api, "V-20: genuine argument error stays distinct from unsupported API");
            expect(error.message.find(test.first ? (test.second.empty() ? "requires a player" : "expected a player")
                : "only valid in a tactical game") != std::string::npos, "V-20: argument/mode error explains the rejected call");
        }
    }
}


// V-25: FogOfWar.Reveal holds a circle of cells in one player's grid until Undo_Reveal releases them; they then regrow. The
// fog cells first (the open/dense selection, holds through a service, the undo, the hash block, the whole-map interplay),
// then the script calls through the production router, the checkpoint, the replay and 1/2/4/8 workers.
void local_reveal_contracts() {
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    const eawr::sim::InlineExecutor inline_executor;
    {
        t::FogRules rules{{}, {}, fixed(100), 10, 10};
        rules.dense_circles = {{{fixed(550), fixed(-550), {}}, fixed(150)}}; // dense cells: radius 2 around cell (5, 5)
        const std::vector<t::Player> players{{1, 1, 100, 1}, {2, 2, 200, 1}};
        t::FogCells fog(rules, players);
        const auto cell = [&](std::size_t player, int column, int row) {
            return fog.values(player)[static_cast<std::size_t>(row) * 10U + static_cast<std::size_t>(column)];
        };
        const auto state = [&] { std::vector<std::uint8_t> bytes; fog.append_state(bytes); return bytes; };
        const auto has_block = [](const std::vector<std::uint8_t>& bytes) {
            const std::uint8_t tag[] = {'S', 'R', 'E', 'V'};
            return std::search(bytes.begin(), bytes.end(), std::begin(tag), std::end(tag)) != bytes.end();
        };
        const auto empty = state();
        expect(!has_block(empty), "V-25: no script reveal, no SREV block");
        // Radius 400 for open cells, 100 for dense cells, centred on cell (5, 5).
        t::FogRevealChange wide{1, false, 7, false, fixed(550), fixed(-550), fixed(400), fixed(100)};
        expect(fog.apply_reveal(wide, inline_executor).has_value(), "V-25: a local reveal applies");
        expect(cell(0, 5, 5) == 255 && cell(0, 5, 6) == 255, "V-25: dense cells within the outer radius show");
        expect(cell(0, 5, 7) == 0 && cell(0, 7, 5) == 0, "V-25: dense cells beyond the outer radius stay fogged");
        expect(cell(0, 5, 9) == 255 && cell(0, 9, 5) == 255 && cell(0, 1, 5) == 255, "V-25: open cells within the larger radius show");
        expect(cell(0, 9, 9) == 0, "V-25: cells beyond the circle stay fogged");
        expect(cell(1, 5, 5) == 0, "V-25: the reveal is for that player alone");
        expect(fog.local_reveal_count() == 1 && has_block(state()), "V-25: the reveal is kept and hashed");
        expect(!fog.apply_reveal(wide, inline_executor), "V-25: a handle in use is refused");
        // A whole-map reveal and its restore keep the script's holds.
        expect(fog.reveal_all(1, inline_executor).has_value() && fog.restore_fog(1, inline_executor).has_value(),
            "V-25: a whole-map reveal and restore apply over a local reveal");
        expect(cell(0, 5, 9) == 255 && cell(0, 5, 7) == 0 && cell(0, 9, 9) == 0, "V-25: the restore keeps exactly the script's cells");
        // A service leaves held cells shown (player 1 is serviced on ticks 1 mod 16).
        expect(fog.advance(1, true, {}, inline_executor).has_value(), "V-25: a service runs");
        expect(cell(0, 5, 5) == 255 && cell(0, 5, 9) == 255, "V-25: held cells survive a service");
        // Radius 100 for open cells, 400 for dense ones: every cell within 400.
        t::FogRevealChange dense{2, false, 8, false, fixed(550), fixed(-550), fixed(100), fixed(400)};
        expect(fog.apply_reveal(dense, inline_executor).has_value(), "V-25: a second reveal applies for another player");
        expect(cell(1, 5, 7) == 255 && cell(1, 7, 5) == 255 && cell(1, 5, 9) == 255, "V-25: an outer radius at least the radius covers dense cells");
        fog.undo_reveal(8);
        fog.undo_reveal(7);
        expect(fog.local_reveal_count() == 0, "V-25: undo forgets the reveals");
        const auto released = state();
        fog.undo_reveal(7);
        expect(state() == released, "V-25: a second undo changes nothing");
        expect(cell(0, 5, 5) == 255, "V-25: released cells keep their value until a service");
        expect(fog.advance(17, true, {}, inline_executor).has_value(), "V-25: the next service runs");
        expect(cell(0, 5, 5) == 238 && cell(0, 5, 9) == 238, "V-25: released cells regrow");
        expect(!has_block(state()), "V-25: no reveal left, no SREV block");
    }

    t::TacticalSetup setup;
    setup.players = {{1, 1, 100, 1}, {2, 2, 200, 1}, {3, 1, 300, 1}};
    setup.units = {{10, 100, 1, {fixed(50), fixed(-50), {}}}, {20, 200, 2, {fixed(450), fixed(-450), {}}}};
    const t::FogRules rules{{}, {}, fixed(100), 6, 6};
    // The cells radius 100 (one cell) holds around unit 20's cell (4, 4).
    const std::vector<std::pair<int, int>> circle{{4, 3}, {3, 4}, {4, 4}, {5, 4}, {4, 5}};
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto made = t::TacticalSession::create(setup, {}, {}, {}, rules);
        expect(made.has_value(), "V-25: fog world starts");
        if (!made) return;
        auto host = ai::make_tactical_host();
        host->world = &made.value();
        host->view = foc::detail::build_view(made.value(), *made.value().snapshot());
        auth::ModuleManifest manifest;
        expect(manifest.add("STORY.LUA", "function Reveal(player, object)\n"
            " reveal = FogOfWar.Reveal(player, object, 100, 100)\n"
            "end\n"
            "function Undo()\n"
            " reveal.Undo_Reveal()\n"
            " reveal.Undo_Reveal()\n"
            "end\n").has_value(), "V-25: reveal module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "V-25: scheduler starts"); return; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "STORY.LUA").has_value(), "V-25: binding registers");
        auth::ScriptEvent reveal;
        reveal.key = {1, auth::first_simulation_producer, 1, 1};
        reveal.target = 1; reveal.kind = auth::ScriptEvent::Kind::call; reveal.name = "Reveal";
        reveal.arguments = {auth::Value{auth::Handle{foc::handle_player, 1}}, auth::Value{auth::Handle{foc::handle_game_object, 20}}};
        expect(scripts.value().submit_event(std::move(reveal)).has_value(), "V-25: reveal event queues");
        auth::ScriptEvent undo;
        undo.key = {40, auth::first_simulation_producer, 1, 2};
        undo.target = 1; undo.kind = auth::ScriptEvent::Kind::call; undo.name = "Undo";
        expect(scripts.value().submit_event(std::move(undo)).has_value(), "V-25: undo event queues");
        auto linked = auth::ScriptedTacticalSession::create(std::move(made).value(), std::move(scripts).value());
        if (!linked) { expect(false, "V-25: scripted world links"); return; }
        auto& session = linked.value();
        for (const auto verb : {foc::verb_fog_reveal, foc::verb_fog_undo_reveal})
            expect(session.register_verb(verb, foc::tactical_ai_detail::translate_order).has_value(), "V-25: production command router");
        std::vector<std::string> hashes;
        bool restored = workers != 1;
        for (std::uint64_t tick = 0; tick < 280; ++tick) {
            host->world = &session.world();
            host->view = foc::detail::build_view(session.world(), *session.world().snapshot());
            const auto stepped = session.step(executor);
            expect(stepped.has_value(), "V-25: the world steps");
            if (!stepped) return;
            expect(stepped.value().scripts.diagnostics.empty(), "V-25: the calls do not abort their thread (the undo runs on the answered object)");
            for (const auto& input : stepped.value().script_input) expect(input.submitted, "V-25: script fog commands reach the replay queue");
            hashes.push_back(stepped.value().world.state_sha256);
            const auto* fog = session.world().fog_cells();
            const auto value = [&](std::size_t player, int column, int row) {
                return fog->values(player)[static_cast<std::size_t>(row) * 6U + static_cast<std::size_t>(column)];
            };
            const auto shown = [&](std::size_t player) {
                std::size_t count = 0;
                for (const auto cell : fog->values(player)) count += cell != 0 ? 1U : 0U;
                return count;
            };
            if (tick == 0) expect(shown(0) == 0, "V-25: the call changes only the next tick");
            if (tick >= 1 && tick < 40) {
                bool held = shown(0) == circle.size();
                for (const auto& [column, row] : circle) held = held && value(0, column, row) == 255;
                expect(held, "V-25: the circle around the object shows for the player");
                expect(shown(1) == 0 && shown(2) == 0, "V-25: no other player, ally or not, sees it");
                expect(fog->local_reveal_count() == 1, "V-25: one reveal is held");
            }
            if (tick == 20 && workers == 1) {
                const auto saved = session.world().save_checkpoint_state();
                auto fresh = t::TacticalSession::create(setup, {}, {}, {}, rules);
                restored = saved && fresh && fresh.value().load_checkpoint_state(saved.value()).has_value()
                    && fresh.value().canonical_state_bytes() == session.world().canonical_state_bytes()
                    && fresh.value().fog_cells()->local_reveal_count() == 1;
            }
            if (tick >= 40) expect(fog->local_reveal_count() == 0, "V-25: the undo releases the reveal");
            if (tick == 279) expect(shown(0) == 0, "V-25: released cells regrow to fog");
        }
        expect(restored, "V-25: a held reveal checkpoints and restores");
        const auto recorded = session.record();
        expect(recorded.commands.size() == 3, "V-25: the reveal and both undos each record one command");
        const auto encoded = t::write_replay(recorded);
        expect(encoded.has_value(), "V-25: the replay encodes");
        if (!encoded) return;
        const auto parsed = t::parse_replay(encoded.value());
        expect(parsed.has_value() && parsed.value().commands == recorded.commands, "V-25: the replay keeps every word");
        if (!parsed) return;
        auto replayed = t::TacticalSession::from_replay(parsed.value(), {}, {}, {}, rules);
        expect(replayed.has_value(), "V-25: recorded reveals replay without Lua");
        if (!replayed) return;
        for (std::size_t tick = 0; tick < hashes.size(); ++tick) {
            auto stepped = replayed.value().step(executor);
            expect(stepped && stepped.value().state_sha256 == hashes[tick], "V-25: the replay reproduces every world hash");
        }
        const auto* first = recorded.commands.empty() ? nullptr : std::get_if<t::ScriptFogRevealPayload>(&recorded.commands[0].payload);
        expect(first != nullptr && !first->undo && first->player == 1 && first->handle != 0 && first->x == fixed(450)
            && first->y == fixed(-450) && first->inner == fixed(100) && first->outer == fixed(100), "V-25: the reveal records its words");
        const auto reject = [&](auto change, const char* what) {
            auto invalid = recorded;
            change(std::get<t::ScriptFogRevealPayload>(invalid.commands[0].payload), invalid.commands[0]);
            expect(!t::write_replay(invalid), what);
        };
        reject([](auto& payload, auto&) { payload.player = 99; }, "V-25: an undeclared player is refused");
        reject([](auto& payload, auto&) { payload.handle = 0; }, "V-25: a zero handle is refused");
        reject([&](auto& payload, auto&) { payload.inner = fixed(-1); }, "V-25: a negative radius is refused");
        reject([](auto&, auto& command) { command.units = {10}; }, "V-25: a unit list is refused");
        auto bad_undo = recorded;
        std::get<t::ScriptFogRevealPayload>(bad_undo.commands[1].payload).player = 1;
        expect(!t::write_replay(bad_undo), "V-25: an undo with more than its handle is refused");
        if (workers == 1) baseline = hashes;
        else expect(hashes == baseline, "V-25: 1/2/4/8 workers agree");
    }
    // Argument checks (script errors), and the object form, which is noted and answers an object whose undo does nothing.
    for (const auto& [call, error] : std::vector<std::pair<std::string, std::string>>{
            {"FogOfWar.Reveal()", "at least 2 parameters"}, {"FogOfWar.Reveal(1, {1, 2, 3}, 5)", "expected a player"},
            {"FogOfWar.Reveal(player, {1, 2, 3})", "3rd parameter"}, {"FogOfWar.Reveal(player, {1, 2, 3}, 'far')", "must be numbers"},
            {"FogOfWar.Reveal(player, {1, 2, 3}, 5, 'far')", "must be numbers"}, {"FogOfWar.Reveal(player, 'nowhere', 5)", "valid position"},
            {"FogOfWar.Reveal(player, object).Undo_Reveal()", ""}}) {
        auto made = t::TacticalSession::create(setup, {}, {}, {}, rules);
        if (!made) return;
        auto host = ai::make_tactical_host();
        host->world = &made.value();
        host->view = foc::detail::build_view(made.value(), *made.value().snapshot());
        auth::ModuleManifest manifest;
        expect(manifest.add("BAD.LUA", "function Check(player, object) " + call + " end\n").has_value(), "V-25: check module loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) return;
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "BAD.LUA").has_value(), "V-25: check binding registers");
        auth::ScriptEvent event;
        event.key = {1, auth::first_simulation_producer, 1, 0}; event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
        event.arguments = {auth::Value{auth::Handle{foc::handle_player, 1}}, auth::Value{auth::Handle{foc::handle_game_object, 20}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "V-25: check call queues");
        const auto report = scripts.value().service(inline_executor);
        expect(report && report.value().commands.empty() && report.value().diagnostics.size() == 1, "V-25: " + call + " issues nothing and reports once");
        if (report && report.value().diagnostics.size() == 1) {
            const auto& diagnostic = report.value().diagnostics[0];
            if (error.empty()) expect(diagnostic.code == auth::codes::unsupported_api, "V-25: the object form is a note, not an error");
            else expect(diagnostic.code != auth::codes::missing_api && diagnostic.message.find(error) != std::string::npos,
                "V-25: " + call + " names its fault");
        }
    }
    // V-26: Temporary_Reveal shows the same circle, holds nothing, and lets it regrow (V-15: gone 193 to 208 ticks later).
    const auto temporary = [&](const std::string& call, const std::size_t workers) {
        struct Run { std::vector<std::size_t> shown, others, held; std::vector<std::string> hashes, notes; } run;
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto made = t::TacticalSession::create(setup, {}, {}, {}, rules);
        if (!made) return run;
        auto host = ai::make_tactical_host();
        host->world = &made.value();
        host->view = foc::detail::build_view(made.value(), *made.value().snapshot());
        auth::ModuleManifest manifest;
        expect(manifest.add("STORY.LUA", "function Show(player, object) " + call + " end\n").has_value(), "V-26: module loads");
        auth::SessionConfig config; config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) return run;
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
        expect(errors.empty() && scripts.value().create_instance(1, "STORY.LUA").has_value(), "V-26: binding registers");
        auth::ScriptEvent event;
        event.key = {1, auth::first_simulation_producer, 1, 0}; event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call; event.name = "Show";
        event.arguments = {auth::Value{auth::Handle{foc::handle_player, 1}}, auth::Value{auth::Handle{foc::handle_game_object, 20}}};
        expect(scripts.value().submit_event(std::move(event)).has_value(), "V-26: call queues");
        auto linked = auth::ScriptedTacticalSession::create(std::move(made).value(), std::move(scripts).value());
        if (!linked) return run;
        auto& session = linked.value();
        for (const auto verb : {foc::verb_fog_reveal, foc::verb_fog_undo_reveal})
            expect(session.register_verb(verb, foc::tactical_ai_detail::translate_order).has_value(), "V-26: production command router");
        for (int tick = 0; tick < 240; ++tick) {
            host->world = &session.world();
            host->view = foc::detail::build_view(session.world(), *session.world().snapshot());
            const auto stepped = session.step(executor);
            if (!stepped) { expect(false, "V-26: the world steps"); return run; }
            for (const auto& note : stepped.value().scripts.diagnostics) run.notes.push_back(note.code + ": " + note.message);
            const auto* fog = session.world().fog_cells();
            const auto lit = [&](const std::size_t player) {
                const auto cells = fog->values(player);
                return static_cast<std::size_t>(std::count_if(cells.begin(), cells.end(), [](const auto cell) { return cell != 0; }));
            };
            run.shown.push_back(lit(0));
            run.others.push_back(lit(1) + lit(2));
            run.held.push_back(fog->local_reveal_count());
            run.hashes.push_back(stepped.value().world.state_sha256);
        }
        return run;
    };
    const auto single = temporary("FogOfWar.Temporary_Reveal(player, object, 100)", 1);
    expect(single.notes.empty() && single.shown.size() == 240, "V-26: the call runs without a note");
    if (single.shown.size() == 240) {
        expect(single.shown[0] == 0 && std::all_of(single.shown.begin() + 1, single.shown.begin() + 190, [&](const auto n) { return n == circle.size(); }),
            "V-26: the circle around the object shows from the next tick and stays while it regrows");
        expect(std::all_of(single.shown.begin() + 212, single.shown.end(), [](const auto n) { return n == 0; }), "V-26: it is fogged again after the regrowth");
        expect(std::all_of(single.others.begin(), single.others.end(), [](const auto n) { return n == 0; }), "V-26: no other player sees it");
        expect(std::all_of(single.held.begin(), single.held.end(), [](const auto n) { return n == 0; }), "V-26: no cell stays held");
    }
    for (const std::size_t workers : {2U, 4U, 8U})
        expect(temporary("FogOfWar.Temporary_Reveal(player, object, 100)", workers).hashes == single.hashes, "V-26: 1/2/4/8 workers agree");
    for (const auto& [call, note] : std::vector<std::pair<std::string, std::string>>{
            {"FogOfWar.Temporary_Reveal(player)", "at least 2 parameters"}, {"FogOfWar.Temporary_Reveal(1, object, 5)", "expected a player"},
            {"FogOfWar.Temporary_Reveal(player, object, 'far')", "must be a number"}, {"FogOfWar.Temporary_Reveal(player, 'nowhere', 5)", "valid position"},
            {"FogOfWar.Temporary_Reveal(player, object)", "without a radius"}}) {
        const auto run = temporary(call, 1);
        expect(run.notes.size() == 1 && run.notes[0].find(note) != std::string::npos
            && std::all_of(run.shown.begin(), run.shown.end(), [](const auto n) { return n == 0; }), "V-26: " + call + " reveals nothing and says why");
    }
}

// legacy #6634 (HCB-75): Letter_Box_In / Letter_Box_Out of a tactical script are presentation requests. They reach the tick's
// presentation list in script order, never the world's input or the replay, and move no world hash (the run is compared with
// one whose scripts make no call). A call without one finite, non-negative number is a named script fault. A valid call returns:
// the statement after each call runs (a test binding `Mark` records it); a host without the function ends the thread at the call.
void letter_box_contracts() {
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    t::TacticalSetup setup;
    setup.players = {{1, 1, 100, 1}, {2, 2, 200, 1}};
    setup.units = {{10, 100, 1, {fixed(50), fixed(-50), {}}}, {20, 200, 2, {fixed(450), fixed(-450), {}}}};
    const t::FogRules rules{{}, {}, fixed(100), 6, 6};
    using Request = std::pair<std::string, std::string>;
    struct Run {
        std::vector<std::string> hashes;
        std::vector<std::pair<std::uint64_t, Request>> requests;
        std::size_t recorded{}, dropped{}, diagnostics{};
        std::string fault;
        std::vector<int> marks; // statements that ran after a call, in order
    };
    const auto run = [&](const std::size_t workers, const bool calls, const std::string& bad) -> std::optional<Run> {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto made = t::TacticalSession::create(setup, {}, {}, {}, rules);
        if (!made) { expect(false, "HCB-75: tactical world starts"); return std::nullopt; }
        auto host = ai::make_tactical_host();
        host->world = &made.value();
        host->view = foc::detail::build_view(made.value(), *made.value().snapshot());
        auth::ModuleManifest manifest;
        // Mark(n) follows every call; the run without calls makes the same Mark calls, so the two differ only by the calls.
        const std::string scene = calls
            ? "function Scene(step)\n if step == 1 then Letter_Box_In(2) Mark(1) elseif step == 2 then Letter_Box_Out(0) Mark(2)\n"
              " elseif step == 3 then Letter_Box_In(0.5) Mark(3) Letter_Box_Out(1.25) Mark(4) end\nend\n"
            : "function Scene(step)\n if step == 1 then Mark(1) elseif step == 2 then Mark(2)\n"
              " elseif step == 3 then Mark(3) Mark(4) end\nend\n";
        expect(manifest.add("LB.LUA", scene + "function Bad() " + bad + " Mark(99) end\n").has_value(), "HCB-75: letterbox module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "HCB-75: scheduler starts"); return std::nullopt; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
        Run out;
        expect(scripts.value().register_binding("Mark", [&out](auth::BindingContext&, const auth::ValueList& args) -> eawr::core::Result<auth::ValueList> {
            const auto* number = args.size() == 1 ? std::get_if<eawr::script::numeric::LuaNumber>(&args[0].data) : nullptr;
            if (number != nullptr) out.marks.push_back(static_cast<int>(*number));
            return eawr::core::Result<auth::ValueList>::success({});
        }).has_value(), "HCB-75: the Mark test binding registers");
        expect(errors.empty() && scripts.value().create_instance(1, "LB.LUA").has_value(), "HCB-75: bindings register");
        for (const auto& [tick, step] : {std::pair{2U, 1}, std::pair{5U, 2}, std::pair{9U, 3}}) {
            auth::ScriptEvent event;
            event.key = {tick, auth::first_simulation_producer, 1, tick};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Scene";
            event.arguments = {auth::Value::number(eawr::script::numeric::LuaNumber(static_cast<std::int64_t>(step)))};
            expect(scripts.value().submit_event(std::move(event)).has_value(), "HCB-75: scene event queues");
        }
        if (!bad.empty()) {
            auth::ScriptEvent event;
            event.key = {11, auth::first_simulation_producer, 1, 11};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Bad";
            expect(scripts.value().submit_event(std::move(event)).has_value(), "HCB-75: bad call queues");
        }
        auto linked = auth::ScriptedTacticalSession::create(std::move(made).value(), std::move(scripts).value());
        if (!linked) { expect(false, "HCB-75: scripted world links"); return std::nullopt; }
        auto& session = linked.value();
        expect(session.register_presentation_verb(foc::verb_letter_box).has_value(), "HCB-75: the verb registers as presentation");
        expect(!session.register_presentation_verb(foc::verb_letter_box).has_value(), "HCB-75: a verb registers once");
        for (std::uint64_t tick = 0; tick < 16; ++tick) {
            host->world = &session.world();
            host->view = foc::detail::build_view(session.world(), *session.world().snapshot());
            const auto stepped = session.step(executor);
            if (!stepped) { expect(false, "HCB-75: letterbox world steps"); return std::nullopt; }
            out.hashes.push_back(stepped.value().world.state_sha256);
            for (const auto& input : stepped.value().script_input) if (!input.submitted) ++out.dropped;
            out.diagnostics += stepped.value().scripts.diagnostics.size();
            for (const auto& diagnostic : stepped.value().scripts.diagnostics) out.fault += diagnostic.message + "|";
            for (const auto& command : stepped.value().presentation) {
                expect(command.verb == foc::verb_letter_box && command.arguments.size() == 2, "HCB-75: presentation holds only the letterbox verb");
                if (command.arguments.size() != 2) continue;
                out.requests.push_back({stepped.value().world.completed_tick, {std::get<std::string>(command.arguments[0].data),
                    std::get<std::string>(command.arguments[1].data)}});
            }
            expect(session.pending_script_commands() == 0, "HCB-75: a presentation request never becomes next tick's world input");
        }
        out.recorded = session.record().commands.size();
        return out;
    };
    std::optional<Run> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto with = run(workers, true, "");
        const auto without = run(workers, false, "");
        if (!with || !without) return;
        const std::vector<int> after_each_call{1, 2, 3, 4};
        expect(with->marks == after_each_call, "HCB-75: the statement after each call runs (the script is not ended at the call)");
        expect(without->marks == after_each_call, "HCB-75: the run without calls makes the same Mark calls");
        expect(with->requests.size() == 4, "HCB-75: four calls make four requests");
        if (with->requests.size() == 4) {
            const auto& r = with->requests;
            expect(r[0].second == Request{"in", "2"}, "HCB-75: Letter_Box_In(2) asks for the bands over 2 s");
            expect(r[1].second == Request{"out", "0"}, "HCB-75: Letter_Box_Out(0) lowers them at once");
            expect(r[2].second == Request{"in", "0.5"} && r[3].second == Request{"out", "1.25"} && r[2].first == r[3].first,
                "HCB-75: two calls in one tick keep their script order");
            expect(r[0].first < r[1].first && r[1].first < r[2].first, "HCB-75: requests come in tick order");
        }
        expect(with->recorded == 0 && without->recorded == 0, "HCB-75: the replay records no letterbox command");
        expect(with->dropped == 0 && with->diagnostics == 0, "HCB-75: the call is neither dropped as unroutable nor a fault");
        expect(without->requests.empty(), "HCB-75: no call, no request");
        expect(with->hashes == without->hashes, "HCB-75: a letterbox call moves no world hash");
        if (!baseline) baseline = with;
        else expect(with->hashes == baseline->hashes && with->requests == baseline->requests, "HCB-75: equal at 1/2/4/8 workers");
    }
    for (const std::string bad : {"Letter_Box_In()", "Letter_Box_In('2')", "Letter_Box_Out(-1)", "Letter_Box_In(1, 2)",
             "Letter_Box_In(0/0)", "Letter_Box_Out(1/0)", "Letter_Box_Out(-1/0)", "Letter_Box_In(nil)"}) {
        const auto faulty = run(1, true, bad);
        if (!faulty) return;
        expect(faulty->requests.size() == 4, "HCB-75: a faulty call makes no request (" + bad + ")");
        expect(faulty->marks == std::vector<int>({1, 2, 3, 4}),
            "HCB-75: the valid calls run on and the faulty call ends only its own thread (" + bad + ")");
        expect(faulty->diagnostics >= 1 && faulty->fault.find("Letter_Box") != std::string::npos,
            "HCB-75: a faulty call is a named script fault (" + bad + ")");
        expect(faulty->hashes.size() == 16, "HCB-75: a faulty call never aborts the match (" + bad + ")");
    }
}

// TSC-01..TSC-14 (docs/behaviour/tactical-story-cinematic.md): the story cinematic camera, the screen fades and the environment calls
// of a battle script are presentation requests. One scene calls each of the thirteen functions; the requests reach the tick's
// presentation list in script order (never the world's input, the replay or a save), the statement after each call runs, and the
// world hashes equal those of a run whose scripts make no call, at 1, 2, 4 and 8 workers. A call with the wrong arguments is a
// named script fault of that thread; a key whose first value is no position is a warning and the thread goes on.
void story_presentation_contracts() {
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    namespace sp = eawr::script::authoritative;
    const auto fixed = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    {
        auto host = ai::make_tactical_host();
        host->ai_world = std::make_shared<ModeWorld>();
        auth::ModuleManifest manifest;
        expect(manifest.add("GALACTIC_TSC.LUA", "function Check() assert(Start_Cinematic_Camera == nil and End_Cinematic_Camera == nil and Set_Cinematic_Camera_Key == nil and Set_Cinematic_Target_Key == nil and Transition_Cinematic_Camera_Key == nil and Transition_Cinematic_Target_Key == nil and Transition_To_Tactical_Camera == nil and Fade_On == nil and Fade_Off == nil and Fade_Screen_In == nil and Fade_Screen_Out == nil and Set_New_Environment == nil and Set_Cinematic_Environment == nil) end").has_value(), "TSC: galactic module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        expect(scripts.has_value(), "TSC: galactic scheduler starts");
        if (scripts) {
            std::vector<eawr::core::Diagnostic> errors;
            foc::tactical_ai_detail::register_tactical_presentation(scripts.value(), host, errors);
            expect(errors.empty() && scripts.value().create_instance(1, "GALACTIC_TSC.LUA").has_value(), "TSC: galactic registration succeeds");
            auth::ScriptEvent event;
            event.key = {1, auth::first_simulation_producer, 1, 0};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
            expect(scripts.value().submit_event(std::move(event)).has_value(), "TSC: galactic check queues");
            const auto result = scripts.value().service(eawr::sim::InlineExecutor{});
            expect(result.has_value() && result.value().diagnostics.empty(), "TSC: galactic mode exposes no story verbs");
        }
    }
    t::TacticalSetup setup;
    setup.players = {{1, 1, 100, 1}, {2, 2, 200, 1}};
    setup.units = {{10, 100, 1, {fixed(50), fixed(-50), {}}}, {20, 200, 2, {fixed(450), fixed(-450), {}}}};
    const t::FogRules rules{{}, {}, fixed(100), 6, 6};
    struct Run {
        std::vector<std::string> hashes;
        std::vector<std::pair<std::uint64_t, eawr::platform::StoryRequest>> requests;
        std::size_t recorded{}, dropped{}, diagnostics{}, other_presentation{};
        std::string fault;
        std::vector<int> marks;
    };
    const auto run = [&](const std::size_t workers, const bool calls, const std::string& bad) -> std::optional<Run> {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto made = t::TacticalSession::create(setup, {}, {}, {}, rules);
        if (!made) { expect(false, "TSC: tactical world starts"); return std::nullopt; }
        auto host = ai::make_tactical_host();
        host->world = &made.value();
        host->view = foc::detail::build_view(made.value(), *made.value().snapshot());
        auth::ModuleManifest manifest;
        // Mark(n) follows every call; the run without calls makes the same Mark calls.
        const std::string scene = calls
            ? "function Scene(step, unit)\n"
              " if step == 1 then Start_Cinematic_Camera(false) Mark(1)\n"
              "  Set_Cinematic_Camera_Key({100, 200, 300}, 1940, 0, 91.5, 1, 0, 0, 0) Mark(2)\n"
              "  Set_Cinematic_Target_Key(unit, 0, 0, 0, 0, unit, 1, 1) Mark(3)\n"
              " elseif step == 2 then Transition_Cinematic_Camera_Key({0, 0, 0}, 6, 500, 10, 97, 1, 0, 0, 0) Mark(4)\n"
              "  Transition_Cinematic_Target_Key(unit, 4, 1, 2, 3, 0, 0, 0, 0) Mark(5)\n"
              " elseif step == 3 then Transition_To_Tactical_Camera(2) Mark(6) End_Cinematic_Camera() Mark(7)\n"
              " elseif step == 4 then Fade_Screen_Out(0.5) Mark(8) Fade_Screen_In(1.25) Mark(9) Fade_On() Mark(10) Fade_Off() Mark(11)\n"
              " elseif step == 5 then Set_New_Environment(1) Mark(12) Set_Cinematic_Environment(true) Mark(13)\n"
              "  Set_Cinematic_Environment(false) Mark(14) Set_New_Environment(2.9) Mark(15)\n"
              "  Start_Cinematic_Mode() Mark(16) End_Cinematic_Mode('ignored', 2) Mark(17) end\nend\n"
            : "function Scene(step, unit)\n"
              " if step == 1 then Mark(1) Mark(2) Mark(3) elseif step == 2 then Mark(4) Mark(5)\n"
              " elseif step == 3 then Mark(6) Mark(7) elseif step == 4 then Mark(8) Mark(9) Mark(10) Mark(11)\n"
              " elseif step == 5 then Mark(12) Mark(13) Mark(14) Mark(15) Mark(16) Mark(17) end\nend\n";
        expect(manifest.add("TSC.LUA", scene + "function Bad() " + bad + " Mark(99) end\n").has_value(), "TSC: story module loads");
        auth::SessionConfig config;
        config.tick_duration = {1, 30};
        auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
        if (!scripts) { expect(false, "TSC: scheduler starts"); return std::nullopt; }
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
        foc::tactical_ai_detail::register_tactical_presentation(scripts.value(), host, errors);
        Run out;
        expect(scripts.value().register_binding("Mark", [&out](auth::BindingContext&, const auth::ValueList& args) -> eawr::core::Result<auth::ValueList> {
            const auto* number = args.size() == 1 ? std::get_if<eawr::script::numeric::LuaNumber>(&args[0].data) : nullptr;
            if (number != nullptr) out.marks.push_back(static_cast<int>(*number));
            return eawr::core::Result<auth::ValueList>::success({});
        }).has_value(), "TSC: the Mark test binding registers");
        expect(errors.empty() && scripts.value().create_instance(1, "TSC.LUA").has_value(), "TSC: bindings register");
        std::uint64_t tick_of_step = 2;
        for (const int step : {1, 2, 3, 4, 5}) {
            auth::ScriptEvent event;
            event.key = {tick_of_step, auth::first_simulation_producer, 1, tick_of_step};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Scene";
            event.arguments = {auth::Value::number(eawr::script::numeric::LuaNumber(static_cast<std::int64_t>(step))),
                auth::Value{auth::Handle{foc::handle_game_object, 10}}};
            expect(scripts.value().submit_event(std::move(event)).has_value(), "TSC: scene event queues");
            tick_of_step += 3;
        }
        if (!bad.empty()) {
            auth::ScriptEvent event;
            event.key = {20, auth::first_simulation_producer, 1, 20};
            event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Bad";
            expect(scripts.value().submit_event(std::move(event)).has_value(), "TSC: bad call queues");
        }
        auto linked = auth::ScriptedTacticalSession::create(std::move(made).value(), std::move(scripts).value());
        if (!linked) { expect(false, "TSC: scripted world links"); return std::nullopt; }
        auto& session = linked.value();
        for (const auto verb : {sp::verb_story_camera, sp::verb_story_fade, sp::verb_story_environment})
            expect(session.register_presentation_verb(verb).has_value(), "TSC: the story verbs register as presentation");
        for (std::uint64_t tick = 0; tick < 24; ++tick) {
            host->world = &session.world();
            host->view = foc::detail::build_view(session.world(), *session.world().snapshot());
            const auto stepped = session.step(executor);
            if (!stepped) { expect(false, "TSC: story world steps"); return std::nullopt; }
            out.hashes.push_back(stepped.value().world.state_sha256);
            for (const auto& input : stepped.value().script_input) if (!input.submitted) ++out.dropped;
            out.diagnostics += stepped.value().scripts.diagnostics.size();
            for (const auto& diagnostic : stepped.value().scripts.diagnostics) out.fault += diagnostic.message + "|";
            for (const auto& command : stepped.value().presentation) {
                const auto request = eawr::platform::parse_story_command(command);
                if (!request) { ++out.other_presentation; continue; }
                out.requests.push_back({stepped.value().world.completed_tick, *request});
            }
            expect(session.pending_script_commands() == 0, "TSC: a presentation request never becomes next tick's world input");
        }
        out.recorded = session.record().commands.size();
        return out;
    };
    const auto close = [](const double a, const double b) { return std::abs(a - b) < 1e-4; };
    using K = eawr::platform::StoryRequestKind;
    std::optional<Run> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto with = run(workers, true, "");
        const auto without = run(workers, false, "");
        if (!with || !without) return;
        std::vector<int> expected_marks;
        for (int i = 1; i <= 17; ++i) expected_marks.push_back(i);
        expect(with->marks == expected_marks, "TSC: the statement after each call runs (no call ends the script)");
        expect(without->marks == expected_marks, "TSC: the run without calls makes the same Mark calls");
        expect(with->requests.size() == 17, "TSC: seventeen calls make seventeen requests");
        if (with->requests.size() == 17) {
            const auto& r = with->requests;
            expect(r[0].second.kind == K::camera_start && !r[0].second.flag, "TSC-01: Start_Cinematic_Camera(false) starts without the story music");
            const auto& a = r[1].second;
            expect(a.kind == K::camera_key && !a.transition && close(a.position[0], 100) && close(a.position[1], 200) && close(a.position[2], 300)
                && close(a.distance, 1940) && close(a.pitch, 0) && close(a.yaw, 91.5) && a.euler && !a.object && !a.use_object_rotation && !a.bounds_center,
                "TSC-02: Set_Cinematic_Camera_Key carries the position and the distance, pitch, yaw and euler flag");
            const auto& b = r[2].second;
            expect(b.kind == K::target_key && !b.transition && close(b.position[0], 50) && close(b.position[1], -50) && !b.euler && b.object == 10U
                && b.use_object_rotation && b.bounds_center,
                "TSC-02: an object as the position gives its position; an object argument attaches, the two flags are read");
            const auto& c = r[3].second;
            expect(c.kind == K::camera_key && c.transition && close(c.seconds, 6) && close(c.distance, 500) && close(c.pitch, 10) && close(c.yaw, 97) && c.euler,
                "TSC-03: Transition_Cinematic_Camera_Key reads its time before the offset");
            const auto& d = r[4].second;
            expect(d.kind == K::target_key && d.transition && close(d.seconds, 4) && close(d.distance, 1) && close(d.pitch, 2) && close(d.yaw, 3) && !d.euler,
                "TSC-03: Transition_Cinematic_Target_Key likewise");
            expect(r[5].second.kind == K::to_tactical && close(r[5].second.seconds, 2), "TSC-04: Transition_To_Tactical_Camera(2)");
            expect(r[6].second.kind == K::camera_end, "TSC-01: End_Cinematic_Camera");
            expect(r[7].second.kind == K::fade_screen_out && close(r[7].second.seconds, 0.5), "TSC-11: Fade_Screen_Out(0.5)");
            expect(r[8].second.kind == K::fade_screen_in && close(r[8].second.seconds, 1.25), "TSC-11: Fade_Screen_In(1.25)");
            expect(r[9].second.kind == K::fade_on && r[10].second.kind == K::fade_off, "TSC-11: Fade_On and Fade_Off");
            expect(r[11].second.kind == K::environment_index && r[11].second.index == 1, "TSC-12: Set_New_Environment(1)");
            expect(r[12].second.kind == K::environment_cinematic && r[12].second.flag && r[13].second.kind == K::environment_cinematic && !r[13].second.flag,
                "TSC-12: Set_Cinematic_Environment(true / false)");
            expect(r[14].second.kind == K::environment_index && r[14].second.index == 2, "TSC-12: Set_New_Environment(2.9) truncates to 2");
            expect(r[15].second.kind == K::cinematic_mode_start && r[16].second.kind == K::cinematic_mode_end,
                "TSC-16: Start_Cinematic_Mode and End_Cinematic_Mode, whose arguments are not read");
            expect(r[0].first == r[1].first && r[1].first == r[2].first && r[2].first < r[3].first, "TSC: requests come in tick order, one script's calls in call order");
        }
        expect(with->other_presentation == 0, "TSC: the presentation list holds only story requests here");
        expect(with->recorded == 0 && without->recorded == 0, "TSC: the replay records no story command");
        expect(with->dropped == 0 && with->diagnostics == 0, "TSC: the calls are neither dropped as unroutable nor a fault");
        expect(without->requests.empty(), "TSC: no call, no request");
        expect(with->hashes == without->hashes, "TSC: the story calls move no world hash");
        if (!baseline) baseline = with;
        else expect(with->hashes == baseline->hashes && with->requests == baseline->requests, "TSC: equal at 1/2/4/8 workers");
    }
    // Wrong arguments are a named script fault of that thread: no request, the valid calls run on, the match goes on.
    for (const std::string bad : {"Set_Cinematic_Camera_Key({1,2,3}, 1)", "Transition_Cinematic_Camera_Key({1,2,3}, 1, 2, 3, 4, 5, 6, 7)",
             "Set_Cinematic_Target_Key({1,2,3}, 'a', 0, 0, 0, 0, 0, 0)", "Transition_Cinematic_Target_Key({1,2,3}, nil, 0, 0, 0, 0, 0, 0, 0)",
             "Transition_To_Tactical_Camera()", "Transition_To_Tactical_Camera('x')", "Fade_Screen_In()", "Fade_Screen_Out('x')",
             "Start_Cinematic_Camera(5)", "Set_New_Environment()", "Set_New_Environment(true)", "Set_Cinematic_Environment(1)",
             "Set_Cinematic_Environment()"}) {
        const auto faulty = run(1, true, bad);
        if (!faulty) return;
        expect(faulty->requests.size() == 17, "TSC: a faulty call makes no request (" + bad + ")");
        expect(faulty->marks.size() == 17, "TSC: the faulty call ends only its own thread (" + bad + ")");
        expect(faulty->diagnostics >= 1, "TSC: a faulty call is a named script fault (" + bad + ")");
        expect(faulty->hashes.size() == 24, "TSC: a faulty call never aborts the match (" + bad + ")");
    }
    // A key whose first value is no position is a warning, not a fault: the thread goes on, no request is made.
    for (const std::string warned : {"Set_Cinematic_Camera_Key('nope', 1, 2, 3, 1, 0, 0, 0)", "Transition_Cinematic_Target_Key(nil, 1, 2, 3, 4, 0, 0, 0, 0)"}) {
        const auto result = run(1, true, warned);
        if (!result) return;
        expect(result->requests.size() == 17, "TSC: a key without a position makes no request (" + warned + ")");
        expect(result->marks.size() == 18 && result->marks.back() == 99, "TSC: and the thread goes on past it (" + warned + ")");
    }
}

void story_lock_contracts() {
    namespace t = eawr::sim::tactical;
    namespace m = eawr::sim::math;
    const auto fixed = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    t::TacticalSetup setup;
    setup.players = {{1, 1, 100, 1}, {2, 2, 200, 1}};
    setup.units = {{10, 100, 1, {fixed(50), fixed(-50), {}}}, {20, 200, 2, {fixed(450), fixed(-450), {}}}};
    auto world = t::TacticalSession::create(setup, {}, {}, {}, t::FogRules{{}, {}, fixed(100), 6, 6});
    if (!world) { expect(false, "story presentation world starts"); return; }
    auto host = ai::make_tactical_host();
    host->world = &world.value();
    host->view = foc::detail::build_view(world.value(), *world.value().snapshot());
    auth::ModuleManifest manifest;
    expect(manifest.add("STORY.LUA", "function Scene() Lock_Controls(1) Lock_Controls(0) Lock_Controls(-1) Lock_Controls(1e-12) Lock_Controls(1) Lock_Controls('bad') end").has_value(), "story presentation module loads");
    auth::SessionConfig config; config.tick_duration = {1, 30};
    auto scripts = auth::ScriptScheduler::create(config, std::move(manifest));
    if (!scripts) { expect(false, "story presentation scheduler starts"); return; }
    std::vector<eawr::core::Diagnostic> errors;
    foc::tactical_ai_detail::register_globals(scripts.value(), host, errors);
    foc::tactical_ai_detail::register_methods(scripts.value(), host, errors);
    foc::tactical_ai_detail::register_tactical_presentation(scripts.value(), host, errors);
    expect(errors.empty() && scripts.value().create_instance(1, "STORY.LUA").has_value(), "story bindings register");
    auth::ScriptEvent event; event.key = {2, auth::first_simulation_producer, 1, 2};
    event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Scene";
    expect(scripts.value().submit_event(std::move(event)).has_value(), "story scene queues");
    auto linked = auth::ScriptedTacticalSession::create(std::move(world).value(), std::move(scripts).value());
    if (!linked) { expect(false, "story presentation session links"); return; }
    auto& session = linked.value();
    expect(session.register_presentation_verb(foc::verb_lock_controls).has_value(), "lock is presentation");
    std::vector<auth::ScriptCommand> requests;
    std::size_t diagnostics = 0;
    const eawr::platform::ThreadWorkerAdapter executor(1);
    for (int tick = 0; tick < 6; ++tick) {
        host->world = &session.world();
        host->view = foc::detail::build_view(session.world(), *session.world().snapshot());
        auto step = session.step(executor);
        if (!step) { expect(false, "story presentation session steps"); return; }
        diagnostics += step.value().scripts.diagnostics.size();
        requests.insert(requests.end(), step.value().presentation.begin(), step.value().presentation.end());
    }
    expect(requests.size() == 6, "six story presentation requests");
    if (requests.size() == 6) {
        expect(requests[0].verb == foc::verb_lock_controls && std::get<bool>(requests[0].arguments[0].data), "lock on request");
        expect(requests[1].verb == foc::verb_lock_controls && !std::get<bool>(requests[1].arguments[0].data), "lock off request");
        expect(!std::get<bool>(requests[2].arguments[0].data), "negative flag unlocks");
        expect(std::get<bool>(requests[3].arguments[0].data), "small positive flag locks");
        expect(std::get<bool>(requests[4].arguments[0].data) && !std::get<bool>(requests[5].arguments[0].data), "invalid flag unlocks");
    }
    expect(diagnostics == 1, "invalid flag is diagnosed");
    expect(session.record().commands.empty(), "story presentation never enters replay input");
}

void faction_controller_inventory() {
    // WSS-35 / GS-02: assigning a faction's controller is insufficient unless
    // its definition and space function set also reach the goal engine.
    const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> {
        return std::nullopt;
    };
    std::map<std::string, std::string, std::less<>> xml;
    for (const auto& path : ai::ai_xml_files()) xml.emplace(path, "<Root></Root>");
    const std::string player_path = "data/xml/ai/players/ai_player_underworld.xml";
    const std::string set_path = "data/xml/ai/goalfunctions/ai_goalset_underworld_space.xml";
    expect(xml.contains(player_path) && xml.contains(set_path), "WSS-35: the Underworld player and space set are loaded");
    xml[player_path] = "<AIPlayerType><Name>AI_Player_Underworld</Name>"
        "<GoalProposalFunctionSets>AI_GoalSet_Underworld_Space</GoalProposalFunctionSets>"
        "<Templates><Space>Test_Space</Space></Templates></AIPlayerType>";
    xml[set_path] = "<FunctionSet><Probe><Goal>Probe</Goal><Function>ReallyBig</Function></Probe></FunctionSet>";
    const auto controller = ai::load_ai_data(xml, converters);
    expect(controller && controller.value().players.contains("AI_PLAYER_UNDERWORLD")
        && controller.value().players.at("AI_PLAYER_UNDERWORLD").function_sets == std::vector<std::string>{"AI_GOALSET_UNDERWORLD_SPACE"}
        && controller.value().players.at("AI_PLAYER_UNDERWORLD").space_templates == std::vector<std::string>{"TEST_SPACE"}
        && controller.value().function_sets.at("AI_GOALSET_UNDERWORLD_SPACE").size() == 1,
        "WSS-35 / GS-02: the Underworld goal engine has its authored controller and space functions");
}




// The installed bytes of every module the setup's admitted object scripts need.
std::optional<auth::ModuleManifest> stock_manifest(const std::filesystem::path& root, const foc::AiSetup& setup) {
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [layer, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}}) {
        auto mounted = eawr::vfs::resolve_manifest_mount(layer, root / folder / "Data");
        if (!mounted) { expect(false, "SOS: installed manifest mount"); return std::nullopt; }
        mounts.push_back(std::move(mounted).value().mount);
    }
    auto files = eawr::vfs::Vfs::mount(mounts);
    if (!files) { expect(false, "SOS: installed VFS"); return std::nullopt; }
    auth::ModuleManifest manifest;
    for (const auto& path : foc::required_modules(setup)) {
        auto script = eawr::script::read_script(files.value(), path);
        if (!script) { expect(false, "SOS: installed module " + path); return std::nullopt; }
        expect(manifest.add(path, std::move(script).value()).has_value(), "SOS: logical stock manifest");
    }
    return manifest;
}


// Installed stock chunks on synthetic immutable inputs: an executable SOS-15/19
// witness, independent of the manually authored fixture scripts below.
void stock_object_scripts(const std::filesystem::path& root) {
    foc::AiSetup setup;
    foc::AiType falcon; falcon.type_id = 100; falcon.lua_script = "ObjectScript_MillenniumFalcon";
    foc::AiType vader; vader.type_id = 101; vader.lua_script = "ObjectScript_VaderTIESquadron";
    setup.content.types = {falcon, vader};
    auto stock = stock_manifest(root, setup);
    if (!stock) return;
    const auto& manifest = *stock;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto host = std::make_shared<foc::detail::Host>(); host->setup = setup;
        host->setup.players = {{1, "REBEL", false, true, {}, false}, {2, "REBEL", false, false, {}, true}};
        for (const auto& type : host->setup.content.types) host->types.emplace(type.type_id, &type);
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        auto view = std::make_shared<foc::detail::WorldView>(); host->view = view;
        const auto fixed = [](int n) { return sim::math::Fixed::from_integer(n).value(); };
        for (const auto id : {10U, 11U}) {
            foc::detail::ViewUnit unit; unit.id = id; unit.type = 100; unit.owner = id == 10 ? 1U : 2U;
            unit.hull = fixed(40); unit.max_hull = fixed(100); unit.shield = Real(1);
            unit.abilities = {{tactical::AbilityKind::invulnerability, false, true, true}};
            view->units.push_back(unit);
        }
        foc::detail::ViewUnit enemy; enemy.id = 20; enemy.owner = 3; view->units.push_back(enemy);
        foc::detail::ViewUnit container; container.id = 30; container.type = 101; container.owner = 1;
        container.container = true; container.members = {31}; view->units.push_back(container);
        foc::detail::ViewUnit leader; leader.id = 31; leader.owner = 1;
        leader.abilities = {{tactical::AbilityKind::replenish_wingmen, false, true, true}}; view->units.push_back(leader);
        container.id = 40; container.members = {41}; view->units.push_back(container);
        leader.id = 41; leader.abilities.clear(); view->units.push_back(leader);
        ai::Engine engine(host, {}, {}); host->engine = &engine;
        ai::EngineContractAccess::threat(engine, 10, 20, 1); ai::EngineContractAccess::threat(engine, 11, 20, 1);
        auth::SessionConfig config; config.tick_duration = {1, 30}; config.script_directories = {"Data/Scripts/Library/"};
        auto created = auth::ScriptScheduler::create(config, manifest);
        if (!created) { expect(false, "SOS: stock scheduler starts"); return; }
        auto scripts = std::move(created).value();
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts, host, errors); foc::tactical_ai_detail::register_methods(scripts, host, errors);
        expect(errors.empty(), "SOS: real bindings for installed stock");
        std::array<std::uint32_t, 3> uses{};
        for (std::uint64_t tick = 1; tick <= 100; ++tick) {
            view->tick = tick;
            // Human is still above its 0.05 boundary while AI is below 0.2.
            if (tick == 35) for (auto& unit : view->units) if (unit.type == 100) unit.shield = Real(1) / Real(10);
            if (tick == 68) for (auto& unit : view->units) if (unit.type == 100) unit.shield = Real(1) / Real(100);
            std::uint64_t sequence = 0; std::uint32_t active = 0, pumps = 0;
            std::vector<auth::ScriptDiagnostic> diagnostics;
            auto prepared = foc::tactical_ai_detail::service_objects(executor, host, scripts, sequence, diagnostics, active, pumps);
            expect(prepared && diagnostics.empty() && active == 4 && pumps <= active, "SOS-42: bounded stock work counts");
            auth::ServiceOptions paced; paced.host_paced = [](std::uint64_t) { return true; };
            auto report = scripts.service(executor, paced);
            if (!report) { expect(false, "SOS: stock service"); return; }
            for (const auto& diagnostic : report.value().diagnostics) std::cerr << diagnostic.code << ' ' << diagnostic.message << '\n';
            expect(report.value().diagnostics.empty(), "SOS: installed scripts have no diagnostic");
            for (const auto& command : report.value().commands) {
                const auto id = command.issuer - foc::first_object_instance;
                expect(command.verb == foc::verb_ability && id != 40, "SOS-19: inherited script cannot grant absent ability");
                if (id == 10) { ++uses[0]; expect(tick >= 35, "SOS-15: AI above threshold holds"); }
                if (id == 11) { ++uses[1]; expect(tick >= 68, "SOS-15: human stricter threshold holds"); }
                if (id == 30) ++uses[2];
            }
            auto hash = scripts.state_hash(executor);
            if (!hash) { expect(false, "SOS: stock canonical hash"); return; }
            if (workers == 1) reference.push_back(hash.value());
            else expect(hash.value() == reference[static_cast<std::size_t>(tick-1)], "SOS: stock 1/2/4/8 equality");
        }
        expect(uses[0] > 0 && uses[1] > 0 && uses[2] > 0, "SOS-15/19: installed AI/human Falcon and Vader visibly fire");
        std::cout << workers << " workers: stock Falcon AI=" << uses[0] << " human=" << uses[1] << " Vader=" << uses[2] << '\n';
    }
}


// SOS-16 scene: Slave_I (102) for AI player 1 at the origin and for human player 2
// far away; enemy player 3 has a squadron container (103, rating 600) whose two
// craft (104, rating 300 each) sit within 200, and ships (105, rating 500).
struct SlaveScene {
    foc::AiSetup setup;
    std::shared_ptr<foc::detail::Host> host;
    std::shared_ptr<foc::detail::WorldView> view;
};


SlaveScene slave_scene(const foc::AiSetup& setup) {
    SlaveScene scene;
    scene.setup = setup;
    scene.host = std::make_shared<foc::detail::Host>();
    scene.host->setup = setup;
    scene.host->setup.players = {{1, "EMPIRE", false, true, {}, false}, {2, "EMPIRE", false, false, {}, true},
        {3, "REBEL", false, true, {}, false}};
    for (const auto& type : scene.host->setup.content.types) scene.host->types.emplace(type.type_id, &type);
    for (const auto& player : scene.host->setup.players) scene.host->players.emplace(player.player, &player);
    scene.view = std::make_shared<foc::detail::WorldView>();
    scene.view->players = {{1, 1, 0}, {2, 1, 1}, {3, 2, 2}};
    scene.host->view = scene.view;
    const auto at = [](int x, int y) {
        return sim::math::Vec3{sim::math::Fixed::from_integer(x).value(), sim::math::Fixed::from_integer(y).value(), {}};
    };
    const auto unit = [&](sim::EntityId id, tactical::TypeId type, tactical::PlayerId owner, sim::math::Vec3 position) {
        foc::detail::ViewUnit out; out.id = id; out.type = type; out.owner = owner; out.position = position;
        return out;
    };
    auto ai_slave = unit(50, 102, 1, at(0, 0));
    ai_slave.abilities = {{tactical::AbilityKind::harmonic_bomb, false, true, false}};
    auto human_slave = unit(51, 102, 2, at(5000, 0));
    human_slave.abilities = {{tactical::AbilityKind::harmonic_bomb, false, true, true}};
    auto team = unit(60, 103, 3, at(100, 0)); team.container = true; team.members = {61, 62};
    auto first = unit(61, 104, 3, at(100, 10)); first.craft = true; first.squadron = 60;
    auto second = unit(62, 104, 3, at(100, -10)); second.craft = true; second.squadron = 60;
    scene.view->units = {ai_slave, human_slave, team, first, second, unit(80, 105, 3, at(5100, 0)), unit(81, 105, 3, at(5100, 50))};
    return scene;
}


// Tick 40 adds a ship beside the AI Slave I; tick 70 adds the human's third contact.
void slave_scene_arrivals(foc::detail::WorldView& view, std::uint64_t tick) {
    const auto add = [&](sim::EntityId id, int x, int y) {
        foc::detail::ViewUnit out; out.id = id; out.type = 105; out.owner = 3;
        out.position = {sim::math::Fixed::from_integer(x).value(), sim::math::Fixed::from_integer(y).value(), {}};
        view.units.push_back(out);
        std::sort(view.units.begin(), view.units.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    };
    if (tick == 40) add(70, 150, 0);
    if (tick == 70) add(82, 5100, -50);
}


foc::AiSetup slave_setup() {
    foc::AiSetup setup;
    foc::AiType slave; slave.type_id = 102; slave.lua_script = "Slave_I";
    foc::AiType squadron; squadron.type_id = 103; squadron.combat_power = Real(600);
    foc::AiType craft; craft.type_id = 104; craft.combat_power = Real(300);
    foc::AiType ship; ship.type_id = 105; ship.combat_power = Real(500);
    setup.content.types = {slave, squadron, craft, ship};
    return setup;
}


// SOS-16: installed Slave_I promotes craft to their team, counts each parent once
// and sums type combat ratings within 200. AI bombs at threat >= 1000 (team 600
// alone stays below; promotion-free counting would reach 1200 at once); an armed
// human needs more than two counted units.
void stock_slave_i(const std::filesystem::path& root) {
    const auto setup = slave_setup();
    auto stock = stock_manifest(root, setup);
    if (!stock) return;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto scene = slave_scene(setup);
        auth::SessionConfig config; config.tick_duration = {1, 30}; config.script_directories = {"Data/Scripts/Library/"};
        auto created = auth::ScriptScheduler::create(config, *stock);
        if (!created) { expect(false, "SOS-16: stock scheduler starts"); return; }
        auto scripts = std::move(created).value();
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts, scene.host, errors);
        foc::tactical_ai_detail::register_methods(scripts, scene.host, errors);
        expect(errors.empty(), "SOS-16: real bindings for installed stock");
        std::array<std::uint32_t, 2> uses{};
        for (std::uint64_t tick = 1; tick <= 160; ++tick) {
            scene.view->tick = tick;
            slave_scene_arrivals(*scene.view, tick);
            std::uint64_t sequence = 0; std::uint32_t active = 0, pumps = 0;
            std::vector<auth::ScriptDiagnostic> diagnostics;
            auto prepared = foc::tactical_ai_detail::service_objects(executor, scene.host, scripts, sequence, diagnostics, active, pumps);
            expect(prepared && diagnostics.empty() && active == 2 && pumps <= active, "SOS-42: bounded Slave I work counts");
            auth::ServiceOptions paced; paced.host_paced = [](std::uint64_t) { return true; };
            auto report = scripts.service(executor, paced);
            if (!report) { expect(false, "SOS-16: stock service"); return; }
            for (const auto& diagnostic : report.value().diagnostics) std::cerr << diagnostic.code << ' ' << diagnostic.message << '\n';
            expect(report.value().diagnostics.empty(), "SOS-16: installed Slave_I has no diagnostic");
            for (const auto& command : report.value().commands) {
                const auto id = command.issuer - foc::first_object_instance;
                expect(command.verb == foc::verb_ability && command.arguments.size() == 4
                    && std::get<Real>(command.arguments[2].data) == Real(static_cast<std::int64_t>(tactical::AbilityKind::harmonic_bomb)),
                    "SOS-16: Slave I requests only its harmonic bomb");
                if (id == 50) { ++uses[0]; expect(tick > 40, "SOS-16: one team parent (600) stays below the AI threshold"); }
                if (id == 51) { ++uses[1]; expect(tick > 70, "SOS-16: two contacts do not arm the human bomb"); }
            }
            auto hash = scripts.state_hash(executor);
            if (!hash) { expect(false, "SOS-16: stock canonical hash"); return; }
            if (workers == 1) reference.push_back(hash.value());
            else expect(hash.value() == reference[static_cast<std::size_t>(tick - 1)], "SOS-16: stock 1/2/4/8 equality");
        }
        expect(uses[0] > 0 && uses[1] > 0, "SOS-16: installed AI and armed human Slave I visibly bomb");
        std::cout << workers << " workers: stock Slave_I AI=" << uses[0] << " human=" << uses[1] << '\n';
    }
}


// SOS-16/43 synthetic contract on the production bindings: parent promotion,
// handle-keyed deduplication, type combat rating, and the sample set across a
// save/restore barrier.
void slave_i_contracts() {
    const std::string module = R"LUA(
function Base_Definitions() ServiceRate = 1; threat = 0; seen = {} end
function Unit_Prox(self_obj, trigger_obj)
    if not trigger_obj.Get_Owner().Is_Enemy(Object.Get_Owner()) then return end
    if trigger_obj.Get_Parent_Object() then trigger_obj = trigger_obj.Get_Parent_Object() end
    if seen[trigger_obj] == nil then
        seen[trigger_obj] = trigger_obj
        threat = threat + trigger_obj.Get_Type().Get_Combat_Rating()
    end
end
function main()
    Object.Event_Object_In_Range(Unit_Prox, 200)
    while true do
        if threat >= 1000 and Object.Is_Ability_Ready('HARMONIC_BOMB') then Object.Activate_Ability('HARMONIC_BOMB', true) end
        sampled = threat; threat = 0; seen = {}
        Object.Service_Wrapper()
        coroutine.yield(true)
    end
end
)LUA";
    const auto setup = slave_setup();
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto scene = slave_scene(setup);
        const auto make_scripts = [&]() {
            auth::ModuleManifest modules;
            expect(modules.add("Data/Scripts/GameObject/SLAVE_I.lua", module).has_value(), "SOS-16: Slave I module");
            auth::SessionConfig config; config.tick_duration = {1, 30};
            auto created = auth::ScriptScheduler::create(config, std::move(modules));
            if (!created) throw std::runtime_error(created.error().message);
            auto scripts = std::move(created).value();
            std::vector<eawr::core::Diagnostic> errors;
            foc::tactical_ai_detail::register_globals(scripts, scene.host, errors);
            foc::tactical_ai_detail::register_methods(scripts, scene.host, errors);
            expect(errors.empty(), "SOS-16: production bindings");
            return scripts;
        };
        auto scripts = make_scripts();
        const auto sampled = [&]() {
            auto value = scripts.read_global(foc::first_object_instance + 50, "sampled");
            const auto* number = value && value.value() ? std::get_if<Real>(&value.value()->data) : nullptr;
            return number != nullptr ? *number : Real(-1);
        };
        std::uint32_t uses = 0;
        bool restored = false;
        for (std::uint64_t tick = 1; tick <= 120; ++tick) {
            scene.view->tick = tick;
            slave_scene_arrivals(*scene.view, tick);
            std::uint64_t sequence = 0; std::uint32_t active = 0, pumps = 0;
            std::vector<auth::ScriptDiagnostic> diagnostics;
            expect(foc::tactical_ai_detail::service_objects(executor, scene.host, scripts, sequence, diagnostics, active, pumps).has_value()
                && diagnostics.empty(), "SOS-16: partitioned attachment and admission");
            auth::ServiceOptions paced; paced.host_paced = [](std::uint64_t) { return true; };
            auto report = scripts.service(executor, paced);
            if (!report) throw std::runtime_error(report.error().message);
            expect(report.value().diagnostics.empty(), "SOS-16: no binding diagnostics");
            for (const auto& command : report.value().commands) {
                if (command.issuer != foc::first_object_instance + 50) continue;
                ++uses;
                expect(tick > 40, "SOS-16: promoted team counts once below the threshold");
            }
            // Before the ship arrives the sample is the team once (600), never its craft.
            if (tick < 40) expect(sampled() == Real(-1) || sampled() == Real(0) || sampled() == Real(600),
                "SOS-16: craft promote to one team parent with its type rating");
            if (tick > 40 && sampled() == Real(1100) && !restored) {
                // SOS-43: the handle-keyed sample and callback survive a restore.
                auto before = scripts.save(executor);
                if (!before) throw std::runtime_error(before.error().message);
                auto fresh = make_scripts();
                expect(fresh.load(before.value()).has_value(), "SOS-43: Slave I restore");
                auto after = fresh.save();
                expect(after && after.value() == before.value(), "SOS-43: Slave I canonical restore bytes");
                scripts = std::move(fresh);
                restored = true;
            }
            auto hash = scripts.state_hash(executor);
            expect(hash.has_value(), "SOS-16: state hashes");
            if (workers == 1 && hash) reference.push_back(hash.value());
            else if (hash) expect(hash.value() == reference[static_cast<std::size_t>(tick - 1)], "SOS-16: 1/2/4/8 equality");
        }
        expect(restored && uses > 0, "SOS-16: team plus ship (600 + 500) bombs after a restore");
    }
}


// SOS-17 scene: Sundered_Heart (106) for AI player 1 at the origin and for human
// player 2 far away; enemy ships (105, rating 500) for player 3. Two enemies sit
// near each Sundered Heart; tick 40 adds a third near each.
struct SunderedScene {
    std::shared_ptr<foc::detail::Host> host;
    std::shared_ptr<foc::detail::WorldView> view;
};


foc::AiSetup sundered_setup() {
    foc::AiSetup setup;
    foc::AiType heart; heart.type_id = 106; heart.lua_script = "Sundered_Heart";
    foc::AiType ship; ship.type_id = 105; ship.combat_power = Real(500);
    setup.content.types = {heart, ship};
    return setup;
}


foc::detail::ViewUnit sundered_unit(sim::EntityId id, tactical::TypeId type, tactical::PlayerId owner, int x, int y) {
    foc::detail::ViewUnit out; out.id = id; out.type = type; out.owner = owner;
    out.position = {sim::math::Fixed::from_integer(x).value(), sim::math::Fixed::from_integer(y).value(), {}};
    return out;
}


SunderedScene sundered_scene(const foc::AiSetup& setup) {
    SunderedScene scene;
    scene.host = std::make_shared<foc::detail::Host>();
    scene.host->setup = setup;
    scene.host->setup.players = {{1, "REBEL", false, true, {}, false}, {2, "REBEL", false, false, {}, true},
        {3, "EMPIRE", false, true, {}, false}};
    for (const auto& type : scene.host->setup.content.types) scene.host->types.emplace(type.type_id, &type);
    for (const auto& player : scene.host->setup.players) scene.host->players.emplace(player.player, &player);
    scene.view = std::make_shared<foc::detail::WorldView>();
    scene.view->players = {{1, 1, 0}, {2, 1, 1}, {3, 2, 2}};
    scene.host->view = scene.view;
    auto ai_heart = sundered_unit(50, 106, 1, 0, 0);
    ai_heart.abilities = {{tactical::AbilityKind::weaken_enemy, false, true, false}};
    auto human_heart = sundered_unit(51, 106, 2, 5000, 0);
    human_heart.abilities = {{tactical::AbilityKind::weaken_enemy, false, true, true}};
    scene.view->units = {ai_heart, human_heart, sundered_unit(70, 105, 3, 400, 0), sundered_unit(71, 105, 3, 450, 50),
        sundered_unit(80, 105, 3, 5400, 0), sundered_unit(81, 105, 3, 5450, 50)};
    return scene;
}


void sundered_arrivals(foc::detail::WorldView& view, std::uint64_t tick) {
    if (tick != 40) return;
    view.units.push_back(sundered_unit(72, 105, 3, 450, -50));
    view.units.push_back(sundered_unit(82, 105, 3, 5450, -50));
    std::sort(view.units.begin(), view.units.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
}


// SOS-17: installed Sundered_Heart exits for a human owner; its AI samples enemies
// within 1000 and, from the third distinct contact, weakens the best local threat
// center (radius 300) above threat 1000, at that point.
void stock_sundered_heart(const std::filesystem::path& root) {
    const auto setup = sundered_setup();
    auto stock = stock_manifest(root, setup);
    if (!stock) return;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto scene = sundered_scene(setup);
        auth::SessionConfig config; config.tick_duration = {1, 30};
        config.script_directories = {"Data/Scripts/Library/", "Data/Scripts/GameObject/"};
        auto created = auth::ScriptScheduler::create(config, *stock);
        if (!created) { expect(false, "SOS-17: stock scheduler starts"); return; }
        auto scripts = std::move(created).value();
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts, scene.host, errors);
        foc::tactical_ai_detail::register_methods(scripts, scene.host, errors);
        expect(errors.empty(), "SOS-17: real bindings for installed stock");
        std::uint32_t uses = 0;
        for (std::uint64_t tick = 1; tick <= 160; ++tick) {
            scene.view->tick = tick;
            sundered_arrivals(*scene.view, tick);
            std::uint64_t sequence = 0; std::uint32_t active = 0, pumps = 0;
            std::vector<auth::ScriptDiagnostic> diagnostics;
            auto prepared = foc::tactical_ai_detail::service_objects(executor, scene.host, scripts, sequence, diagnostics, active, pumps);
            expect(prepared && diagnostics.empty() && pumps <= active, "SOS-42: bounded Sundered Heart work counts");
            auth::ServiceOptions paced; paced.host_paced = [](std::uint64_t) { return true; };
            auto report = scripts.service(executor, paced);
            if (!report) { expect(false, "SOS-17: stock service"); return; }
            for (const auto& diagnostic : report.value().diagnostics) std::cerr << diagnostic.code << ' ' << diagnostic.message << '\n';
            expect(report.value().diagnostics.empty(), "SOS-17: installed Sundered_Heart has no diagnostic");
            for (const auto& command : report.value().commands) {
                const auto id = command.issuer - foc::first_object_instance;
                expect(id == 50, "SOS-17: a human-owned Sundered Heart exits");
                expect(tick > 40, "SOS-17: two contacts do not weaken");
                expect(command.verb == foc::verb_ability && command.arguments.size() == 7
                    && std::get<Real>(command.arguments[2].data) == Real(static_cast<std::int64_t>(tactical::AbilityKind::weaken_enemy)),
                    "SOS-17: Weaken Enemy at a point");
                // Three ships (<= 4) give their mean planar position.
                expect(command.arguments.size() == 7 && std::get_if<Real>(&command.arguments[4].data) != nullptr
                    && std::get<Real>(command.arguments[4].data) == ai::to_single(Real(1300) / Real(3))
                    && std::get_if<Real>(&command.arguments[5].data) != nullptr
                    && std::get<Real>(command.arguments[5].data) == Real(0), "WHE-68: weakened at the cluster mean");
                auto order = foc::tactical_ai_detail::translate_order(command);
                const auto* payload = order ? std::get_if<tactical::AbilityPayload>(&order.value().payload) : nullptr;
                expect(payload != nullptr && payload->ability == tactical::AbilityKind::weaken_enemy && payload->position,
                    "WHE-61: the order carries the weaken point");
                ++uses;
            }
            auto hash = scripts.state_hash(executor);
            if (!hash) { expect(false, "SOS-17: stock canonical hash"); return; }
            if (workers == 1) reference.push_back(hash.value());
            else expect(hash.value() == reference[static_cast<std::size_t>(tick - 1)], "SOS-17: stock 1/2/4/8 equality");
        }
        expect(uses > 0, "SOS-17: installed AI Sundered Heart visibly weakens");
        std::cout << workers << " workers: stock Sundered_Heart AI=" << uses << '\n';
    }
}


// SOS-17/43, WHE-68 synthetic contract on the production bindings: an object-keyed
// sample crosses the boundary, the position wrapper is valid, answers its point
// and round-trips bit-exactly through save/load, and positions Weaken Enemy.
void sundered_contracts() {
    for (const std::uint32_t bits : {0x00000000U, 0x80000000U, 0x00000001U, 0x80000001U, 0x00400001U, 0x007fffffU,
             0x00800000U, 0x3f800000U, 0x43d8aaabU, 0xc479fff0U, 0x7f7fffffU, 0x7f800000U, 0xff800000U}) {
        expect(ai::binary32_bits(ai::binary32_value(bits)) == bits, "position wrapper: binary32 bits round-trip");
    }
    expect(ai::binary32_value(0x3f800000U) == Real(1), "position wrapper: 1.0 decodes exactly");
    for (const Real value : {Real(1) / Real(3), Real(1300) / Real(3), Real(-7) / Real(10), Real(123456789)}) {
        expect(ai::binary32_value(ai::binary32_bits(value)) == ai::to_single(value), "position wrapper: single rounding");
    }
    const std::string module = R"LUA(
function Base_Definitions() ServiceRate = 1; seen = {}; count = 0; fired = 0 end
function Unit_Prox(self_obj, trigger_obj)
    if not trigger_obj.Get_Owner().Is_Enemy(Object.Get_Owner()) then return end
    if seen[trigger_obj] == nil then
        seen[trigger_obj] = trigger_obj
        count = count + 1
        if count >= 3 and Object.Is_Ability_Ready('WEAKEN_ENEMY') then
            local pos, threat = Find_Best_Local_Threat_Center(seen, 300)
            if pos ~= nil and pos.Is_Valid() and threat > 1000 then
                held = pos; held_threat = threat
                held_x, held_y, held_z = pos.Get_XYZ()
                Object.Activate_Ability('WEAKEN_ENEMY', pos)
                fired = fired + 1
            end
        end
    end
end
function main()
    Object.Event_Object_In_Range(Unit_Prox, 1000)
    while true do
        count = 0; seen = {}
        Object.Service_Wrapper()
        coroutine.yield(true)
    end
end
)LUA";
    const auto setup = sundered_setup();
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto scene = sundered_scene(setup);
        const auto make_scripts = [&]() {
            auth::ModuleManifest modules;
            expect(modules.add("Data/Scripts/GameObject/SUNDERED_HEART.lua", module).has_value(), "SOS-17: module");
            auth::SessionConfig config; config.tick_duration = {1, 30};
            auto created = auth::ScriptScheduler::create(config, std::move(modules));
            if (!created) throw std::runtime_error(created.error().message);
            auto scripts = std::move(created).value();
            std::vector<eawr::core::Diagnostic> errors;
            foc::tactical_ai_detail::register_globals(scripts, scene.host, errors);
            foc::tactical_ai_detail::register_methods(scripts, scene.host, errors);
            expect(errors.empty(), "SOS-17: production bindings");
            return scripts;
        };
        auto scripts = make_scripts();
        const auto global = [&](std::string_view name) -> std::optional<auth::Value> {
            auto value = scripts.read_global(foc::first_object_instance + 50, name);
            if (!value || !value.value() || std::holds_alternative<std::monostate>(value.value()->data)) return std::nullopt;
            return *value.value();
        };
        std::uint32_t uses = 0;
        bool restored = false;
        for (std::uint64_t tick = 1; tick <= 120; ++tick) {
            scene.view->tick = tick;
            sundered_arrivals(*scene.view, tick);
            std::uint64_t sequence = 0; std::uint32_t active = 0, pumps = 0;
            std::vector<auth::ScriptDiagnostic> diagnostics;
            expect(foc::tactical_ai_detail::service_objects(executor, scene.host, scripts, sequence, diagnostics, active, pumps).has_value()
                && diagnostics.empty(), "SOS-17: partitioned attachment and admission");
            auth::ServiceOptions paced; paced.host_paced = [](std::uint64_t) { return true; };
            auto report = scripts.service(executor, paced);
            if (!report) throw std::runtime_error(report.error().message);
            expect(report.value().diagnostics.empty(), "SOS-17: no binding diagnostics");
            for (const auto& command : report.value().commands) {
                if (command.issuer != foc::first_object_instance + 50) continue;
                ++uses;
                expect(tick > 40 && command.arguments.size() == 7, "SOS-17: the third contact weakens at a point");
            }
            if (!restored && global("held")) {
                const auto before_bytes = scripts.save(executor);
                if (!before_bytes) throw std::runtime_error(before_bytes.error().message);
                const auto held = global("held");
                const auto x = global("held_x");
                auto fresh = make_scripts();
                expect(fresh.load(before_bytes.value()).has_value(), "SOS-43: Sundered Heart restore");
                auto after = fresh.save();
                expect(after && after.value() == before_bytes.value(), "SOS-43: canonical restore bytes");
                scripts = std::move(fresh);
                const auto* wrapper = held ? std::get_if<auth::Handle>(&held->data) : nullptr;
                const auto restored_held = global("held");
                const auto* back = restored_held ? std::get_if<auth::Handle>(&restored_held->data) : nullptr;
                expect(wrapper != nullptr && back != nullptr && wrapper->kind == foc::handle_position && *wrapper == *back,
                    "SOS-43: the position wrapper round-trips exactly");
                const auto* x_number = x ? std::get_if<Real>(&x->data) : nullptr;
                expect(x_number != nullptr && *x_number == ai::to_single(Real(1300) / Real(3)), "WHE-68: wrapper answers the cluster mean");
                const auto threat = global("held_threat");
                const auto* threat_number = threat ? std::get_if<Real>(&threat->data) : nullptr;
                expect(threat_number != nullptr && *threat_number == Real(1500), "WHE-68: company power sums within the radius");
                restored = true;
            }
            auto hash = scripts.state_hash(executor);
            expect(hash.has_value(), "SOS-17: state hashes");
            if (workers == 1 && hash) reference.push_back(hash.value());
            else if (hash) expect(hash.value() == reference[static_cast<std::size_t>(tick - 1)], "SOS-17: 1/2/4/8 equality");
        }
        expect(restored && uses > 0, "SOS-17: the synthetic Sundered Heart weakens");
    }
}


// SOS-11 scene: Interdictor-like ships (108) with MISSILE_SHIELD for AI player 1
// and human player 2; enemy player 3 has a laser ship (110) and a rocket ship
// (109). The AI's deadly enemy is the laser ship until tick 40, then the rocket
// ship; the human's is the rocket ship throughout and autofire arms at tick 70.
struct ShieldScene {
    std::shared_ptr<foc::detail::Host> host;
    std::shared_ptr<foc::detail::WorldView> view;
    std::unique_ptr<ai::Engine> engine;
};


foc::AiSetup shield_setup() {
    foc::AiSetup setup;
    foc::AiType cruiser; cruiser.type_id = 108; cruiser.lua_script = "ObjectScript_MissileShield";
    foc::AiType rockets; rockets.type_id = 109; rockets.object_projectile = 300;
    foc::AiType lasers; lasers.type_id = 110; lasers.object_projectile = 301;
    setup.content.types = {cruiser, rockets, lasers};
    setup.content.projectile_categories = {{300, foc::ai_projectile_rocket}, {301, 0U}};
    // GA-20: the projectile types have no AiType row. The rocket (300) authors no Tech_Level, the laser (301) authors 2.
    using Levels = std::vector<std::pair<tactical::TypeId, std::int32_t>>;
    setup.content.catalog_tech_levels = std::make_shared<const Levels>(Levels{{108, 1}, {109, 1}, {110, 1}, {300, 0}, {301, 2}});
    return setup;
}


ShieldScene shield_scene(const foc::AiSetup& setup) {
    ShieldScene scene;
    scene.host = std::make_shared<foc::detail::Host>();
    scene.host->setup = setup;
    scene.host->setup.players = {{1, "EMPIRE", false, true, {}, false}, {2, "EMPIRE", false, false, {}, true},
        {3, "REBEL", false, true, {}, false}};
    for (const auto& type : scene.host->setup.content.types) scene.host->types.emplace(type.type_id, &type);
    for (const auto& player : scene.host->setup.players) scene.host->players.emplace(player.player, &player);
    scene.view = std::make_shared<foc::detail::WorldView>();
    scene.view->players = {{1, 1, 0}, {2, 1, 1}, {3, 2, 2}};
    scene.host->view = scene.view;
    const auto unit = [](sim::EntityId id, tactical::TypeId type, tactical::PlayerId owner) {
        foc::detail::ViewUnit out; out.id = id; out.type = type; out.owner = owner; return out;
    };
    auto ai_cruiser = unit(50, 108, 1);
    ai_cruiser.abilities = {{tactical::AbilityKind::missile_shield, false, true, false}};
    auto human_cruiser = unit(51, 108, 2);
    human_cruiser.abilities = {{tactical::AbilityKind::missile_shield, false, true, false}};
    scene.view->units = {ai_cruiser, human_cruiser, unit(70, 110, 3), unit(71, 109, 3)};
    scene.engine = std::make_unique<ai::Engine>(scene.host, ai::AiData{}, std::vector<ai::PlanDef>{});
    scene.host->engine = scene.engine.get();
    ai::EngineContractAccess::threat(*scene.engine, 50, 70, 1);
    ai::EngineContractAccess::threat(*scene.engine, 51, 71, 1);
    return scene;
}


void shield_events(ShieldScene& scene, std::uint64_t tick) {
    if (tick == 40) ai::EngineContractAccess::threat(*scene.engine, 50, 71, 5);
    if (tick == 70) scene.view->units[1].abilities[0].autofire = true;
}


// Counts missile-shield requests; checks their kinds and the AI/human gates.
void shield_commands(const auth::ServiceReport& report, std::uint64_t tick, std::array<std::uint32_t, 2>& uses) {
    for (const auto& command : report.commands) {
        const auto id = command.issuer - foc::first_object_instance;
        expect(command.verb == foc::verb_ability && command.arguments.size() == 4
            && std::get<Real>(command.arguments[2].data) == Real(static_cast<std::int64_t>(tactical::AbilityKind::missile_shield)),
            "SOS-11: only MISSILE_SHIELD is requested");
        if (id == 50) { ++uses[0]; expect(tick > 40, "SOS-11: a laser-armed deadly enemy does not raise the shield"); }
        if (id == 51) { ++uses[1]; expect(tick > 70, "SOS-11: a human shield waits for autofire"); }
    }
}


// SOS-11: installed ObjectScript_MissileShield raises the shield against a deadly
// enemy that fires an affected projectile; AI owners act at once, human owners
// only with autofire.
void stock_missile_shield(const std::filesystem::path& root) {
    const auto setup = shield_setup();
    auto stock = stock_manifest(root, setup);
    if (!stock) return;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto scene = shield_scene(setup);
        auth::SessionConfig config; config.tick_duration = {1, 30}; config.script_directories = {"Data/Scripts/Library/"};
        auto created = auth::ScriptScheduler::create(config, *stock);
        if (!created) { expect(false, "SOS-11: stock scheduler starts"); return; }
        auto scripts = std::move(created).value();
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts, scene.host, errors);
        foc::tactical_ai_detail::register_methods(scripts, scene.host, errors);
        expect(errors.empty(), "SOS-11: real bindings for installed stock");
        std::array<std::uint32_t, 2> uses{};
        for (std::uint64_t tick = 1; tick <= 160; ++tick) {
            scene.view->tick = tick;
            shield_events(scene, tick);
            std::uint64_t sequence = 0; std::uint32_t active = 0, pumps = 0;
            std::vector<auth::ScriptDiagnostic> diagnostics;
            auto prepared = foc::tactical_ai_detail::service_objects(executor, scene.host, scripts, sequence, diagnostics, active, pumps);
            expect(prepared && diagnostics.empty() && active == 2 && pumps <= active, "SOS-42: bounded missile-shield work counts");
            auth::ServiceOptions paced; paced.host_paced = [](std::uint64_t) { return true; };
            auto report = scripts.service(executor, paced);
            if (!report) { expect(false, "SOS-11: stock service"); return; }
            for (const auto& diagnostic : report.value().diagnostics) std::cerr << diagnostic.code << ' ' << diagnostic.message << '\n';
            expect(report.value().diagnostics.empty(), "SOS-11: installed missile shield has no diagnostic");
            shield_commands(report.value(), tick, uses);
            auto hash = scripts.state_hash(executor);
            if (!hash) { expect(false, "SOS-11: stock canonical hash"); return; }
            if (workers == 1) reference.push_back(hash.value());
            else expect(hash.value() == reference[static_cast<std::size_t>(tick - 1)], "SOS-11: stock 1/2/4/8 equality");
        }
        expect(uses[0] > 0 && uses[1] > 0, "SOS-11: installed AI and armed human shields visibly rise");
        std::cout << workers << " workers: stock missile shield AI=" << uses[0] << " human=" << uses[1] << '\n';
    }
}


// SOS-11 synthetic contract on the production bindings: the deadly enemy's
// projectile types decide, with the AI/human autofire split and a restore.
void missile_shield_contracts() {
    const std::string module = R"LUA(
function Base_Definitions() ServiceRate = 1 end
function main()
    local human = Object.Get_Owner().Is_Human()
    while true do
        if (not human or Object.Is_Ability_Autofire('MISSILE_SHIELD')) and Object.Is_Ability_Ready('MISSILE_SHIELD') then
            local enemy = FindDeadlyEnemy(Object)
            if enemy then
                for _, projectile in pairs(enemy.Get_All_Projectile_Types()) do
                    local affected = projectile.Is_Affected_By_Missile_Shield()
                    local level = projectile.Get_Tech_Level and projectile.Get_Tech_Level()
                    assert(level == (affected and 0 or 2), 'GA-20: a projectile type answers its own tech level')
                    if affected then
                        Object.Activate_Ability('MISSILE_SHIELD', true)
                        break
                    end
                end
            end
        end
        coroutine.yield(true)
    end
end
)LUA";
    const auto setup = shield_setup();
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto scene = shield_scene(setup);
        const auto make_scripts = [&]() {
            auth::ModuleManifest modules;
            expect(modules.add("Data/Scripts/GameObject/OBJECTSCRIPT_MISSILESHIELD.lua", module).has_value(), "SOS-11: module");
            auth::SessionConfig config; config.tick_duration = {1, 30};
            auto created = auth::ScriptScheduler::create(config, std::move(modules));
            if (!created) throw std::runtime_error(created.error().message);
            auto scripts = std::move(created).value();
            std::vector<eawr::core::Diagnostic> errors;
            foc::tactical_ai_detail::register_globals(scripts, scene.host, errors);
            foc::tactical_ai_detail::register_methods(scripts, scene.host, errors);
            expect(errors.empty(), "SOS-11: production bindings");
            return scripts;
        };
        auto scripts = make_scripts();
        std::array<std::uint32_t, 2> uses{};
        for (std::uint64_t tick = 1; tick <= 120; ++tick) {
            scene.view->tick = tick;
            shield_events(scene, tick);
            std::uint64_t sequence = 0; std::uint32_t active = 0, pumps = 0;
            std::vector<auth::ScriptDiagnostic> diagnostics;
            expect(foc::tactical_ai_detail::service_objects(executor, scene.host, scripts, sequence, diagnostics, active, pumps).has_value()
                && diagnostics.empty(), "SOS-11: partitioned attachment and admission");
            auth::ServiceOptions paced; paced.host_paced = [](std::uint64_t) { return true; };
            auto report = scripts.service(executor, paced);
            if (!report) throw std::runtime_error(report.error().message);
            expect(report.value().diagnostics.empty(), "SOS-11: no binding diagnostics");
            shield_commands(report.value(), tick, uses);
            if (tick == 55) {
                auto before = scripts.save(executor);
                if (!before) throw std::runtime_error(before.error().message);
                auto fresh = make_scripts();
                expect(fresh.load(before.value()).has_value(), "SOS-43: missile-shield restore");
                auto after = fresh.save();
                expect(after && after.value() == before.value(), "SOS-43: canonical restore bytes");
                scripts = std::move(fresh);
            }
            auto hash = scripts.state_hash(executor);
            expect(hash.has_value(), "SOS-11: state hashes");
            if (workers == 1 && hash) reference.push_back(hash.value());
            else if (hash) expect(hash.value() == reference[static_cast<std::size_t>(tick - 1)], "SOS-11: 1/2/4/8 equality");
        }
        expect(uses[0] > 0 && uses[1] > 0, "SOS-11: AI and armed human shields rise");
    }
}


// WTA-31/DT-01: a hit, by a projectile or any other sourced route, is a hit for Unit_Damaged (a craft as its
// squadron, deliberate when aimed), and adds the hull and shield it took to the threat only from a tracked
// source, above zero and on a DAMAGE_TRACKING victim.
void sourced_damage_tracking() {
    auto host = std::make_shared<foc::detail::Host>();
    auto view = std::make_shared<foc::detail::WorldView>(); host->view = view;
    view->units.reserve(16);
    const auto add = [&](sim::EntityId id, tactical::PlayerId owner, sim::EntityId target) -> foc::detail::ViewUnit& {
        foc::detail::ViewUnit unit; unit.id = id; unit.owner = owner; unit.attack_target = target;
        unit.damage_tracking = true;
        view->units.push_back(unit);
        return view->units.back();
    };
    add(10, 2, 0); add(11, 2, 0); add(12, 2, 0); add(13, 2, 0); add(14, 2, 0); add(15, 2, 0);
    add(16, 2, 0).damage_tracking = false;
    add(20, 1, 10);
    auto& craft = add(21, 1, 0); craft.craft = true; craft.squadron = 30;
    add(22, 0, 0);
    auto& squadron = add(30, 1, 12); squadron.container = true; squadron.members = {21};
    ai::Engine engine(host, {}, {}); host->engine = &engine;
    const auto sourced = [](sim::EntityId source, sim::EntityId victim, int lost, bool tracked) {
        tactical::CombatEvent event;
        event.tick = 31; event.kind = tactical::CombatEventKind::sourced_damage;
        event.shooter = source; event.target = victim;
        event.origin.x = sim::math::Fixed::from_integer(lost).value();
        event.outcome = tracked ? tactical::sourced_damage_tracked : 0U;
        return event;
    };
    const auto projectile = [](sim::EntityId shooter, sim::EntityId victim, int lost, bool tracked) {
        tactical::CombatEvent event;
        event.tick = 31; event.kind = tactical::CombatEventKind::projectile_hit;
        event.shooter = shooter; event.target = victim;
        event.threat_lost = sim::math::Fixed::from_integer(lost).value();
        event.threat_tracked = tracked;
        return event;
    };
    ModeWorld world;
    world.fixture_combat_events = {sourced(20, 10, 5, true), sourced(20, 10, 3, true), sourced(22, 11, 7, false),
        sourced(21, 12, 0, true), projectile(20, 13, 6, true), projectile(20, 13, 2, true), projectile(20, 14, 0, true),
        projectile(22, 15, 4, false), sourced(20, 16, 5, true), projectile(20, 16, 5, true)};
    ai::EngineContractAccess::track_damage(engine, world, 31);
    const auto beam = ai::EngineContractAccess::last_hit(engine, 10);
    expect(beam && beam->first == 20 && beam->second, "WTA-31: a sourced hit is the victim's last hit, deliberate when aimed");
    const auto threat = ai::EngineContractAccess::threat_of(engine, 10, 20);
    expect(threat && *threat == ai::real(8), "DT-01: each sourced hit adds the hull and shield it took");
    const auto field = ai::EngineContractAccess::last_hit(engine, 11);
    expect(field && field->first == 22 && !field->second, "WTA-31: an untracked source still raises the hit");
    expect(!ai::EngineContractAccess::threat_of(engine, 11, 22), "DT-01: an untracked source enters no threat");
    const auto swarm = ai::EngineContractAccess::last_hit(engine, 12);
    expect(swarm && swarm->first == 30 && swarm->second, "WTA-31: a craft's sourced hit counts for its squadron");
    expect(!ai::EngineContractAccess::threat_of(engine, 12, 30), "DT-01: a hit that took nothing adds no threat");
    const auto shot = ai::EngineContractAccess::threat_of(engine, 13, 20);
    expect(shot && *shot == ai::real(8), "DT-01: each projectile hit adds the hull and shield it took, not its damage");
    const auto hardpoint = ai::EngineContractAccess::last_hit(engine, 14);
    expect(hardpoint && hardpoint->first == 20 && !ai::EngineContractAccess::threat_of(engine, 14, 20),
        "DT-01: a projectile hit that took no hull or shield is a hit but adds no threat");
    expect(!ai::EngineContractAccess::threat_of(engine, 15, 22), "DT-01: an untracked shooter's hit enters no threat");
    const auto station = ai::EngineContractAccess::last_hit(engine, 16);
    expect(station && station->first == 20 && !ai::EngineContractAccess::threat_of(engine, 16, 20),
        "DT-01: an object without DAMAGE_TRACKING is hit but keeps no threat");
}


// DT-01: a projectile hit's amount reaches the threat record in a real AI session, and a checkpoint taken on the tick
// of the first booked hit restores to the same record: the continued and restored runs agree tick by tick, and the
// AI owner's freestore finds the shooter as its unit's deadly enemy in both.
void projectile_threat_checkpoint() {
    namespace math = eawr::sim::math;
    const auto whole = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    const auto at = [&](std::int64_t x) { return math::Vec3{whole(x), {}, {}}; };
    tactical::TacticalSetup setup;
    setup.seed = 7402;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
    setup.units = {{1, 101, 2, at(0), math::identity_quat(), {}}, {2, 102, 1, at(300), math::identity_quat(), {}}};
    const std::vector<tactical::SensorProfile> sensors{{101, whole(3000)}, {102, whole(3000)}};
    tactical::DurabilityTable health;
    health.damage.emplace();
    health.damage->damage_types = 1;
    health.damage->armor_types = 1;
    health.damage->armor_mods = {whole(1)};
    health.damage->shield_recharge_frames = 90;
    tactical::DurabilityProfile shooter_health, victim_health;
    shooter_health.type_id = 101; shooter_health.max_hull = whole(2000);
    victim_health.type_id = 102; victim_health.max_hull = whole(300); victim_health.damage_tracking = true;
    health.profiles = {shooter_health, victim_health};
    tactical::WeaponProfile laser;
    laser.range = whole(700);
    laser.min_recharge_hundredths = 300;
    laser.max_recharge_hundredths = 400;
    laser.pulse_count = 5;
    laser.pulse_delay_frames = 6;
    laser.cone_width = whole(175);
    laser.cone_height = whole(160);
    laser.opportunity_when_idle = true;
    laser.opportunity_when_targeting = true;
    laser.fire_a = at(20);
    laser.shot = tactical::ShotProfile{whole(10), 0, whole(25), whole(700), true, true, {}};
    tactical::CombatTable combat;
    const tactical::CollisionBox box{{whole(-20), whole(-10), whole(-10)}, {whole(20), whole(10), whole(10)}};
    tactical::CombatProfile shooter, victim;
    shooter.type_id = 101; shooter.category_bits = 1; shooter.max_attack_distance = whole(700);
    shooter.weapons = {laser}; shooter.collision = box;
    victim.type_id = 102; victim.category_bits = 2; victim.collision = box;
    combat.profiles = {shooter, victim};
    foc::AiSetup ai_setup;
    ai_setup.seed = setup.seed;
    ai_setup.players = {{1, "SYNTHETIC", false, true, ""}, {2, "SYNTHETIC", false, false, ""}};
    ai_setup.freestore_module = "Data/Scripts/FreeStore/ThreatFree.lua";
    ai_setup.bounds = foc::AiBounds{eawr::script::numeric::LuaNumber(-1000), eawr::script::numeric::LuaNumber(1000),
        eawr::script::numeric::LuaNumber(1000), eawr::script::numeric::LuaNumber(-1000)};
    ai_setup.xml = {{"data/xml/gameconstants.xml", "<Root><AI_SpaceThreatDecayStep>0.05</AI_SpaceThreatDecayStep></Root>"}};
    foc::AiType victim_type;
    victim_type.type_id = 102; victim_type.name = "THREAT_VICTIM"; victim_type.locomotor = true; victim_type.moves = true;
    ai_setup.content.types = {victim_type};
    std::map<std::string, std::string> modules{
        {"Data/Scripts/FreeStore/ThreatFree.lua",
            "function Base_Definitions() ServiceRate=0; UnitServiceRate=0; seen=0 end\n"
            "function main() while true do coroutine.yield(true) end end\n"
            "function FreeStoreService() end\n"
            "function On_Unit_Service(object) if FindDeadlyEnemy(object) then seen=seen+1 end end\n"},
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"},
        {"Data/Scripts/Library/PGBaseDefinitions.lua", ""}};
    for (const auto name : {"PGCommands", "PGBase", "PGDebug", "PGEvents", "PGTaskForce"})
        modules.emplace(std::string("Data/Scripts/Library/") + name + ".lua", "");
    auto created = tactical::TacticalSession::create(setup, sensors, health, {}, std::nullopt, combat);
    expect(created.has_value(), "DT-01: threat checkpoint world creates");
    if (!created) return;
    auto session = foc::create_session(std::move(created).value(), ai_setup, modules);
    expect(session.has_value(), "DT-01: threat checkpoint session starts");
    if (!session) { std::cerr << session.error().message << '\n'; return; }
    const sim::InlineExecutor executor;
    std::optional<auth::ScriptedTacticalSession> uninterrupted;
    std::size_t compared = 0;
    for (std::uint64_t frame = 1; frame <= 240 && compared < 90; ++frame) {
        auto tick = session.value().step(executor);
        expect(tick.has_value(), "DT-01: threat checkpoint session steps");
        if (!tick) return;
        if (uninterrupted) {
            auto control = uninterrupted->step(executor);
            expect(control && control.value().state_sha256 == tick.value().state_sha256,
                "DT-01: a restored threat record continues tick by tick as the uninterrupted one");
            ++compared;
            continue;
        }
        const auto events = session.value().world().snapshot()->combat_events();
        const bool booked = std::any_of(events.begin(), events.end(), [](const tactical::CombatEvent& event) {
            return event.kind == tactical::CombatEventKind::projectile_hit && event.target == 2 && event.threat_lost.raw() > 0
                && event.threat_tracked;
        });
        if (!booked) continue;
        const auto saved = session.value().save_scripts();
        const auto checkpoint = session.value().world().save_checkpoint_state();
        auto prepared = foc::prepare_session(ai_setup, modules);
        auto rebuilt_world = tactical::TacticalSession::from_replay(session.value().record(), sensors, health, {},
            std::nullopt, combat);
        expect(saved && checkpoint && prepared && rebuilt_world, "DT-01: the tick of a booked hit checkpoints");
        if (!saved || !checkpoint || !prepared || !rebuilt_world) return;
        expect(rebuilt_world.value().load_checkpoint_state(checkpoint.value()).has_value(), "DT-01: the world restores");
        auto restored = auth::ScriptedTacticalSession::restore(std::move(rebuilt_world).value(),
            std::move(prepared.value().scripts), saved.value());
        expect(restored && prepared.value().bind(restored.value()), "DT-01: the AI restores with its threat record");
        if (!restored) return;
        const auto again = restored.value().save_scripts();
        expect(again && again.value().native == saved.value().native,
            "DT-01: the restored threat record saves to the same bytes");
        uninterrupted.emplace(std::move(session).value());
        session = std::move(restored);
    }
    expect(compared == 90, "DT-01: a projectile hit was booked and both runs continued");
    for (auto* run : {&session.value(), uninterrupted ? &*uninterrupted : nullptr}) {
        if (run == nullptr) continue;
        const auto saved = run->save_scripts();
        auto inspect = foc::prepare_session(ai_setup, modules);
        expect(saved && inspect && inspect.value().scripts.load(saved.value().scheduler), "DT-01: freestore state reads back");
        if (!saved || !inspect) continue;
        const auto seen = inspect.value().scripts.read_global(foc::freestore_instance(1), "seen");
        const auto* count = seen && seen.value() ? std::get_if<Real>(&seen.value()->data) : nullptr;
        expect(count && *count > Real(0), "DT-01: the freestore finds the shooter as its unit's deadly enemy");
    }
}


// SOS-15/19/40..44: synthetic behavior witnesses use the production attachment,
// pacing, bindings, callback graph and persistence paths.
// SOS-10/12/13/14/18: execute installed authored chunks through the production
// lifecycle on mod-shaped types; no runtime type-name test identifies a ship.
void stock_script_admission(const std::filesystem::path& root) {
    using K = tactical::AbilityKind;
    struct Case { const char* script; K ability; bool renamed{}; };
    for (const auto test : {Case{"ObjectScript_PowerToShields", K::defend},
             Case{"ObjectScript_PointDefense", K::laser_defense}, Case{"ObjectScript_MC30", K::cluster_bomb},
             Case{"ObjectScript_Krayt", K::self_destruct}, Case{"ObjectScript_IG2000", K::corrupt_systems},
             Case{"ObjectScript_Krayt", K::self_destruct, true}}) {
        const bool mc30 = test.ability == K::cluster_bomb;
        const bool krayt = test.ability == K::self_destruct;
        const bool proximity = mc30 || krayt || test.ability == K::corrupt_systems;
        foc::AiSetup setup;
        foc::AiType source; source.type_id = 110; source.lua_script = test.script;
        foc::AiType team; team.type_id = 103; team.combat_power = Real(600);
        foc::AiType craft; craft.type_id = 104; craft.combat_power = Real(300);
        foc::AiType ship; ship.type_id = 105; ship.combat_power = Real(700); ship.locomotor = true;
        ship.hardpoint_projectiles = {300};
        setup.content.types = {source, team, craft, ship};
        setup.content.projectile_categories.emplace(300, foc::ai_projectile_missile);
        auto stock = stock_manifest(root, setup);
        if (!stock) return;
        if (test.renamed) {
            const auto* original = stock->find("Data/Scripts/GameObject/OBJECTSCRIPT_KRAYT.lua");
            expect(original != nullptr, "SOS-01: original authored chunk exists");
            if (!original) return;
            const auto copy = *original;
            expect(stock->add("Data/Scripts/GameObject/MOD_AUTHORED.lua", copy).has_value(),
                "SOS-01: renamed authored copy enters the logical manifest");
            setup.content.types.front().lua_script = "Mod_Authored";
            const auto modules = foc::required_modules(setup);
            expect(std::find(modules.begin(), modules.end(), "Data/Scripts/GameObject/MOD_AUTHORED.lua") != modules.end(),
                "SOS-01: arbitrary authored module name is required from data");
        }
        std::vector<std::string> reference;
        std::vector<std::string> reference_commands;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto scene = slave_scene(setup);
            for (auto& unit : scene.view->units) {
                if (unit.id == 50 || unit.id == 51) {
                    unit.type = 110;
                    unit.abilities = {{test.ability, false, true, false}};
                    unit.hull = sim::math::Fixed::from_integer(unit.id == 50 ? 40 : 21).value();
                    unit.max_hull = sim::math::Fixed::from_integer(100).value();
                    unit.damage_rate = sim::math::Fixed::from_integer(20).value();
                }
                // The callback query sees the craft at 200; distance exclusion
                // must use their promoted parent's 149 position.
                if (unit.id == 60) unit.position.x = sim::math::Fixed::from_integer(mc30 ? 149 : 200).value();
                if (unit.craft) unit.position.x = sim::math::Fixed::from_integer(200).value();
                if (unit.id == 80 || unit.id == 81) unit.position.x = sim::math::Fixed::from_integer(5200).value();
                if (unit.owner == 3) unit.shield = Real(1);
            }
            // An inherited script cannot grant an ability absent in XML.
            auto absent = scene.view->units.front(); absent.id = 52; absent.abilities.clear();
            scene.view->units.insert(scene.view->units.begin() + 2, absent);
            if (!mc30 && !krayt) {
                std::erase_if(scene.view->units, [](const auto& unit) { return unit.container || unit.craft; });
                scene.view->units.push_back(sundered_unit(70, 105, 3, 200, 0));
                scene.view->units.back().shield = Real(1);
            }
            std::sort(scene.view->units.begin(), scene.view->units.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
            ai::Engine engine(scene.host, {}, {}); scene.host->engine = &engine;
            auth::SessionConfig config; config.tick_duration = {1, 30};
            config.script_directories = {"Data/Scripts/Library/", "Data/Scripts/GameObject/"};
            const auto make_scripts = [&]() {
                auto created = auth::ScriptScheduler::create(config, *stock);
                if (!created) throw std::runtime_error(created.error().message);
                auto scripts = std::move(created).value();
                std::vector<eawr::core::Diagnostic> errors;
                foc::tactical_ai_detail::register_globals(scripts, scene.host, errors);
                foc::tactical_ai_detail::register_methods(scripts, scene.host, errors);
                expect(errors.empty(), "SOS migration: production bindings register");
                return scripts;
            };
            auto scripts = make_scripts();
            const auto number = [&](std::uint64_t object, std::string_view name) -> std::optional<Real> {
                auto value = scripts.read_global(foc::first_object_instance + object, name);
                if (!value || !value.value()) return {};
                const auto* n = std::get_if<Real>(&value.value()->data);
                return n ? std::optional<Real>(*n) : std::nullopt;
            };
            const auto restore = [&]() {
                auto saved = scripts.save(executor);
                if (!saved) throw std::runtime_error(saved.error().message);
                auto restored = make_scripts();
                expect(restored.load(saved.value()).has_value(), "SOS-43: migrated script restores");
                auto bytes = restored.save(executor);
                expect(bytes && bytes.value() == saved.value(), "SOS-43: sample/callback/commands restore byte-exactly");
                scripts = std::move(restored);
            };
            std::array<unsigned, 2> uses{};
            bool removed = false, previous_sample_fired = false, saved_sample = false, saved_command = false;
            unsigned empty_warnings = 0;
            std::uint64_t sample_tick = 0;
            std::vector<std::string> commands;
            for (std::uint64_t tick = 1; tick <= 320; ++tick) {
                scene.view->tick = tick;
                for (auto& unit : scene.view->units) {
                    if (tick == 40 && unit.id == 60) unit.position.x = sim::math::Fixed::from_integer(150).value();
                    if (unit.id == 50 || unit.id == 51) {
                        if (tick == 70) unit.damage_rate = sim::math::Fixed::from_integer(21).value();
                        if (tick == 100 && unit.id == 51) {
                            unit.abilities.front().autofire = true;
                            unit.hull = sim::math::Fixed::from_integer(20).value();
                        }
                        if (tick == 160 && unit.id == 51) unit.abilities.front().autofire = false;
                        if (tick == 220 && unit.id == 51) unit.abilities.front().autofire = true;
                        if (tick == 280) unit.abilities.front().ready = false;
                    }
                }
                if (tick == 70) {
                    scene.view->units.push_back(sundered_unit(71, 105, 3, 200, 50));
                    scene.view->units.back().shield = Real(1);
                    scene.view->units.push_back(sundered_unit(82, 105, 3, 5200, -50));
                    scene.view->units.back().shield = Real(1);
                    // Point defence only reacts to an affected deadly enemy.
                    ai::EngineContractAccess::threat(engine, 50, 71, 1);
                    ai::EngineContractAccess::threat(engine, 51, 82, 1);
                    std::sort(scene.view->units.begin(), scene.view->units.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
                }
                if (proximity && sample_tick != 0 && tick == sample_tick + 1) {
                    // Keep the old sample across save/load, then move all AI
                    // contacts out before the next due update consumes it.
                    for (auto& unit : scene.view->units) if (unit.owner == 3 && unit.position.x < sim::math::Fixed::from_integer(1000).value())
                        unit.position.x = sim::math::Fixed::from_integer(10000).value();
                    removed = true;
                }
                std::uint64_t sequence = 0; std::uint32_t active = 0, pumps = 0;
                std::vector<auth::ScriptDiagnostic> diagnostics;
                expect(foc::tactical_ai_detail::service_objects(executor, scene.host, scripts, sequence, diagnostics, active, pumps).has_value()
                    && diagnostics.empty() && pumps <= active, "SOS-42: migrated attachment work is bounded");
                auth::ServiceOptions paced; paced.host_paced = [](std::uint64_t) { return true; };
                auto report = scripts.service(executor, paced);
                if (!report) throw std::runtime_error(report.error().message);
                for (const auto& diagnostic : report.value().diagnostics) std::cerr << diagnostic.code << ' ' << diagnostic.message << '\n';
                for (const auto& diagnostic : report.value().diagnostics) {
                    const bool empty_warning = test.ability == K::corrupt_systems
                        && diagnostic.code == auth::codes::script_warning
                        && diagnostic.message == "Find_Best_Local_Threat_Center -- no objects supplied";
                    expect(empty_warning, "SOS migration: only the sourced empty-sample warning is admitted");
                    if (empty_warning) ++empty_warnings;
                }
                for (const auto& command : report.value().commands) {
                    const auto id = command.issuer - foc::first_object_instance;
                    expect((id == 50 || id == 51) && command.verb == foc::verb_ability,
                        "SOS-44: only an authored ready ability can be commanded");
                    expect(tick > 70, "SOS migration: threshold/deadly-enemy gate holds");
                    expect(command.arguments.size() >= 4 && std::get<Real>(command.arguments[2].data) == Real(static_cast<int>(test.ability)),
                        "SOS migration: only the script's ability is requested");
                    expect(foc::tactical_ai_detail::translate_order(command).has_value(), "SOS migration: command translates to native payload");
                    if (id == 50) { ++uses[0]; if (removed) previous_sample_fired = true; }
                    if (id == 51) {
                        ++uses[1];
                        expect(test.ability != K::corrupt_systems && tick > 100 && (tick < 160 || tick > 220),
                            "SOS migration: human exit and autofire transitions retain their authored gates");
                    }
                    expect(tick < 280, "SOS migration: readiness prevents later commands");
                    commands.push_back(std::to_string(tick) + ":" + std::to_string(id));
                    if (!saved_command) { restore(); saved_command = true; }
                }
                if (mc30 || krayt) {
                    const auto threat = number(50, "nearby_unit_threat");
                    if (tick < 40 && threat) expect(*threat == (mc30 ? Real(0) : Real(600)),
                        "SOS-13/14: promote parent before distance exclusion and deduplicate craft");
                    if (mc30 && tick >= 40 && tick < 70 && threat) expect(*threat <= Real(600),
                        "SOS-13: one promoted team stays below the AI threshold");
                    if (tick >= 70 && threat && *threat >= Real(1200) && sample_tick == 0) {
                        sample_tick = tick; restore(); saved_sample = true;
                    }
                } else if (test.ability == K::corrupt_systems && tick >= 70 && sample_tick == 0) {
                    // This update's collected objects are consumed at the next pump.
                    sample_tick = tick + 30; // leave enough time for the due wrapper to collect
                }
                if (tick == 20) restore(); // before the next due service
                auto hash = scripts.state_hash(executor);
                expect(hash.has_value(), "SOS migration: canonical hash is available");
                if (workers == 1 && hash) reference.push_back(hash.value());
                else if (hash) expect(hash.value() == reference[static_cast<std::size_t>(tick - 1)],
                    "SOS migration: 1/2/4/8 worker hashes agree");
            }
            expect(uses[0] > 0 && (test.ability == K::corrupt_systems ? uses[1] == 0 : uses[1] > 0),
                "SOS migration: stock AI and supported human paths visibly act");
            if (test.ability == K::corrupt_systems) expect(empty_warnings > 0 && uses[0] > 0,
                "WHE-68: empty table warns, returns nil and continues to a later IG-2000 activation");
            if (mc30 || krayt) expect(saved_sample && previous_sample_fired,
                "SOS-13/14/43: restored previous sample acts after current contacts leave");
            if (workers == 1) reference_commands = commands;
            else expect(commands == reference_commands, "SOS migration: 1/2/4/8 effects agree");
            std::cout << test.script << ' ' << workers << " workers AI=" << uses[0] << " human=" << uses[1] << '\n';
        }
    }
}

// SOS-44: data admission must not attach a second decision consumer while a
// native payload profile still owns the same object's script service.
void native_object_script_ownership() {
    const std::array names{"ObjectScript_PowerToShields", "ObjectScript_Krayt", "ObjectScript_MC30",
        "ObjectScript_PointDefense", "ObjectScript_IG2000"};
    for (unsigned kind = 0; kind < names.size(); ++kind) {
        auto setup = slave_setup(); setup.content.types.front().lua_script = names[kind];
        setup.content.types.front().point_defence_script = kind == 3;
        setup.content.types.front().corrupt_systems_script = kind == 4;
        auto scene = slave_scene(setup);
        tactical::TacticalSetup initial;
        initial.players = {{1, 1, 1, tactical::player_flag_commandable}};
        initial.units = {{50, 102, 1, {}, sim::math::identity_quat(), {}}};
        tactical::AbilityProfile ability; ability.kind = tactical::AbilityKind::turbo;
        ability.expiration_frames = 30; ability.recharge_frames = 30;
        tactical::UnitAbilityProfile profile; profile.type_id = 102; profile.abilities = {ability};
        profile.defend_script = kind == 0; profile.self_destruct_script = kind == 1; profile.mc30_script = kind == 2;
        tactical::AbilityTable table; table.profiles = {profile};
        auto created = tactical::TacticalSession::create(initial, {}, {}, {}, std::nullopt, {}, {}, table);
        expect(created.has_value(), "SOS-44: native ownership world creates");
        if (!created) continue;
        auto world = std::move(created).value(); scene.host->world = &world;
        auth::ModuleManifest manifest;
        expect(manifest.add(std::string("Data/Scripts/GameObject/") + names[kind] + ".lua", "function main() end").has_value(),
            "SOS-44: authored module is present despite native ownership");
        auto scheduler = auth::ScriptScheduler::create({}, std::move(manifest));
        if (!scheduler) { expect(false, "SOS-44: ownership scheduler creates"); continue; }
        std::uint64_t sequence = 0; std::uint32_t active = 0, pumps = 0;
        std::vector<auth::ScriptDiagnostic> diagnostics;
        expect(foc::tactical_ai_detail::service_objects(sim::InlineExecutor{}, scene.host, scheduler.value(),
            sequence, diagnostics, active, pumps).has_value() && diagnostics.empty() && active == 0
            && scheduler.value().object_scripts().empty(), "SOS-44: all five native owners suppress duplicate Lua attachment");

        // SOS-46: both module admission routes freeze the same native omission,
        // including after rebuilding a world whose content still names the script.
        setup.players = {{1, "OWNER", false, false, ""}};
        auto admission_table = table;
        tactical::DurabilityTable health;
        if (kind == 1) {
            auto& manual = admission_table.profiles.front().abilities.front();
            manual.kind = tactical::AbilityKind::self_destruct;
            manual.spawned = tactical::SpawnedAbilityProfile{};
            manual.spawned->type = 999;
            manual.spawned->blast.damage = sim::math::Fixed::from_integer(1).value();
            manual.spawned->blast.radius = sim::math::Fixed::from_integer(1).value();
            tactical::DurabilityProfile hull; hull.type_id = 102;
            hull.max_hull = sim::math::Fixed::from_integer(100).value();
            health.profiles = {hull};
        }
        for (const bool omitted : {false, true}) for (const bool cached : {false, true}) {
            eawr::script::ScriptModules modules;
            for (const auto& path : foc::required_modules(setup, false)) modules.emplace(path, "");
            modules["Data/Scripts/Library/PGAICommands.lua"] =
                "function Base_Definitions() EnemyContrastTypes={} FriendlyContrastTypes={} end";
            if (!omitted) modules[std::string("Data/Scripts/GameObject/") + names[kind] + ".lua"] = "function main() end";
            if (cached) {
                auto selected = eawr::skirmish::select_ai_modules(modules, setup);
                expect(selected.has_value(), "SOS-46: cached native root admission succeeds");
                if (!selected) return;
                modules = std::move(selected).value();
            }
            auto session_world = tactical::TacticalSession::create(initial, {}, health, {}, std::nullopt, {}, {}, admission_table);
            if (!session_world) { expect(false, "SOS-46: native omission world creates"); return; }
            auto session = foc::create_session(std::move(session_world).value(), setup, modules);
            expect(session.has_value(), "SOS-46: missing native-owned root permits session creation");
            if (!session) return;
            const auto check_profiles = [&](const auto& bound) {
                const auto* admitted = bound.world().abilities().find(102);
                expect(admitted && admitted->abilities == admission_table.profiles.front().abilities
                    && admitted->special == profile.special
                    && admitted->defend_script == (!omitted && kind == 0)
                    && admitted->self_destruct_script == (!omitted && kind == 1)
                    && admitted->mc30_script == (!omitted && kind == 2),
                    "SOS-46: omit only native script decisions, preserving manual ability profiles");
            };
            check_profiles(session.value());
            expect(session.value().step(sim::InlineExecutor{}).has_value(), "SOS-46: native omission session advances");
            if (kind == 1) {
                const auto state = session.value().world().ability_state(50);
                expect(state && state->self_destruct_script.has_value() == !omitted,
                    "SOS-46: absent Krayt Lua runs no native self-destruct service; present control runs");
            }
            auto saved = session.value().save_scripts();
            auto checkpoint = session.value().world().save_checkpoint_state();
            auto rebuilt_world = tactical::TacticalSession::from_replay(session.value().record(), {}, health, {}, std::nullopt, {}, {}, admission_table);
            auto prepared = foc::prepare_session(setup, modules);
            expect(saved && checkpoint && rebuilt_world && prepared, "SOS-46: native omission checkpoint prepares");
            if (!saved || !checkpoint || !rebuilt_world || !prepared) return;
            expect(rebuilt_world.value().load_checkpoint_state(checkpoint.value()).has_value(), "SOS-46: native omission checkpoint loads");
            auto restored = auth::ScriptedTacticalSession::restore(std::move(rebuilt_world).value(), std::move(prepared.value().scripts), saved.value());
            expect(restored && prepared.value().bind(restored.value()), "SOS-46: restored bridge rebinds native omission");
            if (!restored) return;
            check_profiles(restored.value());
            const auto continued = session.value().step(sim::InlineExecutor{});
            const auto resumed = restored.value().step(sim::InlineExecutor{});
            expect(continued && resumed && continued.value().state_sha256 == resumed.value().state_sha256,
                "SOS-46: native omission checkpoint continuation is identical");
            if (kind == 1 && omitted) {
                const tactical::PlayerCommand manual{{restored.value().completed_tick(), 1, 0}, {50},
                    tactical::AbilityPayload{tactical::AbilityKind::self_destruct, tactical::AbilityAction::activate}};
                expect(restored.value().step(sim::InlineExecutor{}, std::span(&manual, 1)).has_value(),
                    "SOS-46: manual self-destruct still executes after missing-script restore");
                const auto state = restored.value().world().ability_state(50);
                expect(state && state->slots.front().active && !state->self_destruct_script,
                    "SOS-46: manual self-destruct countdown needs no object-script attachment");
            }
        }
    }
}


// SOS-42: production provider, independent partition order and a rebuilt host.
class ReverseObjectTurns final : public sim::PartitionExecutor {
public:
    std::size_t worker_count() const noexcept override { return 8; }
    eawr::core::Result<void> execute(std::size_t count, const std::function<void(std::size_t)>& run) const override {
        for (std::size_t at = count; at != 0; --at) run(at - 1);
        return eawr::core::Result<void>::success();
    }
};


// A test-only reference keeps the previous barrier admission, clock and draw key.
// It reuses the original host helper rather than estimating authored Lua cadence.
class LegacyObjectTurnReference final : public auth::ScriptEngine {
public:
    explicit LegacyObjectTurnReference(std::shared_ptr<foc::detail::Host> host) : host_(std::move(host)) {}
    eawr::core::Result<void> initialize_fresh(const tactical::TacticalSession& world, auth::ScriptScheduler& scripts) override {
        const sim::InlineExecutor executor;
        return prepare(executor,world,scripts);
    }
    eawr::core::Result<auth::ServiceOptions> before_service(const tactical::TacticalSession& world,
        const tactical::TacticalTick&, auth::ScriptScheduler& scripts) override {
        const sim::InlineExecutor executor;
        return options(executor,world,scripts);
    }
    eawr::core::Result<auth::ServiceOptions> before_service(const sim::PartitionExecutor& executor,
        const tactical::TacticalSession& world, const tactical::TacticalTick&, auth::ScriptScheduler& scripts) override {
        return options(executor,world,scripts);
    }
private:
    eawr::core::Result<void> prepare(const sim::PartitionExecutor& executor,
        const tactical::TacticalSession& world, auth::ScriptScheduler& scripts) {
        host_->world=&world; host_->snapshot=world.snapshot();
        host_->view=foc::detail::build_view(world,*host_->snapshot,&executor);
        std::uint64_t sequence{};
        std::uint32_t active{},pumps{};
        std::vector<auth::ScriptDiagnostic> diagnostics;
        auto result=foc::tactical_ai_detail::service_objects(executor,host_,scripts,sequence,diagnostics,active,pumps);
        if (!result) return result;
        if (!diagnostics.empty()) return eawr::core::Result<void>::failure(foc::detail::make_error(diagnostics.front().code,diagnostics.front().message));
        return eawr::core::Result<void>::success();
    }
    eawr::core::Result<auth::ServiceOptions> options(const sim::PartitionExecutor& executor,
        const tactical::TacticalSession& world, auth::ScriptScheduler& scripts) {
        if (auto result=prepare(executor,world,scripts);!result) return eawr::core::Result<auth::ServiceOptions>::failure(result.error());
        auth::ServiceOptions result;
        result.host_paced=[](std::uint64_t) { return true; };
        return eawr::core::Result<auth::ServiceOptions>::success(std::move(result));
    }
    std::shared_ptr<foc::detail::Host> host_;
};


void object_turn_cadence_pins() {
    struct Pin { const char* rule; sim::EntityId object; std::vector<std::uint64_t> before,after; };
    const std::vector<Pin> pins{
        {"SOS-15",10,{1,2,62,122,183},{1,14,75,136,197}},
        {"SOS-19",20,{1,2,62,122,183},{1,15,75,136,197}},
        {"SOS-16",30,{1,25,85,146,206},{1,47,107,167}},
        {"SOS-17",40,{1,4,64,124,185},{1,56,117,178}},
        {"SOS-11",50,{1,5,65,125,186},{1,40,100,161}}};
    const std::map<std::string,std::string> modules{
        {"Data/Scripts/GameObject/PHASE_PROBE.lua",
            "function Base_Definitions() ServiceRate=2; calls=0 end\n"
            "function main() sample=GameRandom.Get_Float(); while true do calls=calls+1; Object.Move_To({calls,0,0}); coroutine.yield(true) end end"},
        {"Data/Scripts/Library/PGAICommands.lua","function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
    const sim::InlineExecutor executor;
    const eawr::platform::ThreadWorkerAdapter checkpoint_workers(4);
    for (const auto& pin : pins) {
        tactical::TacticalSetup initial;
        initial.seed=5678; initial.players={{1,1,1,tactical::player_flag_commandable}};
        initial.units={{pin.object,100,1}};
        foc::AiSetup config;
        config.seed=initial.seed;config.players={{1,"REBEL",false,false,""}};
        foc::AiType type;type.type_id=100;type.lua_script="PHASE_PROBE";config.content.types={type};
        for (const bool legacy : {true,false}) {
            auto world=tactical::TacticalSession::create(initial);
            auto session=[&]() -> eawr::core::Result<auth::ScriptedTacticalSession> {
                if (!legacy) return foc::create_session(std::move(world).value(),config,modules);
                auto host=std::make_shared<foc::detail::Host>();host->setup=config;
                for (const auto& entry : host->setup.content.types) host->types.emplace(entry.type_id,&entry);
                for (const auto& player : host->setup.players) host->players.emplace(player.player,&player);
                auth::ModuleManifest manifest;
                for (const auto& [path,bytes] : modules) expect(bool(manifest.add(path,bytes)),"SOS cadence manifest");
                auth::SessionConfig setup;setup.seed=config.seed;setup.tick_duration={1,30};
                setup.script_directories={"Data/Scripts/Library/","Data/Scripts/GameObject/"};
                auto scripts=auth::ScriptScheduler::create(setup,std::move(manifest));
                std::vector<eawr::core::Diagnostic> errors;
                foc::tactical_ai_detail::register_globals(scripts.value(),host,errors);
                foc::tactical_ai_detail::register_methods(scripts.value(),host,errors);
                expect(errors.empty(),"SOS cadence production bindings");
                auto result=auth::ScriptedTacticalSession::create(std::move(world).value(),std::move(scripts).value());
                expect(bool(result.value().register_verb(foc::verb_move,foc::tactical_ai_detail::translate_order)),"SOS cadence move translator");
                expect(bool(result.value().set_engine(std::make_shared<LegacyObjectTurnReference>(host))),"SOS cadence legacy owner");
                return result;
            }();
            expect(bool(session),"SOS cadence session creates");if (!session) return;
            std::vector<std::uint64_t> actual, new_orders;
            std::optional<auth::ScriptedTacticalSession> uninterrupted;
            for (std::uint64_t frame=0;frame<220;++frame) {
                auto tick=session.value().step(uninterrupted
                    ? static_cast<const sim::PartitionExecutor&>(checkpoint_workers) : executor);
                expect(bool(tick),"SOS cadence step");if (!tick) return;
                expect(tick.value().scripts.diagnostics.empty(),"SOS cadence has no binding fault");
                if (uninterrupted) {
                    auto control_tick=uninterrupted->step(executor);
                    expect(control_tick && control_tick.value().state_sha256==tick.value().state_sha256,
                        "SOS-43: nonzero-rate checkpoint preserves every later hash across worker counts");
                }
                if (!legacy && frame==8) {
                    const auto saved=session.value().save_scripts();
                    const auto checkpoint=session.value().world().save_checkpoint_state();
                    auto prepared=foc::prepare_session(config,modules);
                    auto rebuilt_world=tactical::TacticalSession::from_replay(session.value().record());
                    expect(saved && checkpoint && prepared && rebuilt_world,"SOS-43: checkpoint between nonzero-rate pumps captures");
                    if (!saved || !checkpoint || !prepared || !rebuilt_world) return;
                    auto loaded=rebuilt_world.value().load_checkpoint_state(checkpoint.value());
                    expect(bool(loaded),"SOS-43: between-pump world checkpoint restores");if (!loaded) return;
                    auto rebuilt=auth::ScriptedTacticalSession::restore(std::move(rebuilt_world).value(),std::move(prepared.value().scripts),saved.value());
                    expect(rebuilt && prepared.value().bind(rebuilt.value()),"SOS-43: between-pump Lua clock and due admission restore");
                    if (!rebuilt) { std::cerr<<rebuilt.error().message<<'\n'; return; }
                    expect(rebuilt.value().save_scripts().value().scheduler==saved.value().scheduler,
                        "SOS-43: between-pump rebind preserves canonical Lua bytes");
                    uninterrupted.emplace(std::move(session).value());session=std::move(rebuilt);
                }
                if (!legacy && frame==1) {
                    auto saved=session.value().save_scripts();
                    auto inspect=foc::prepare_session(config,modules);
                    expect(saved && inspect && inspect.value().scripts.load(saved.value().scheduler),"SOS cadence state inspection");
                    if (saved && inspect) {
                        const auto id=foc::first_object_instance+pin.object;
                        const auto last=inspect.value().scripts.read_global(id,"LastService");
                        const auto sample=inspect.value().scripts.read_global(id,"sample");
                        auto phase=foc::tactical_ai_detail::object_phase_random(config.seed,1,id);
                        auth::RandomStream vm(config.seed,2|auth::turn_random_domain,id);
                        const auto offset=phase.next_unit();
                        const auto draw=Real(vm.next_below(std::uint64_t{1}<<15))/Real(32767);
                        expect(last && sample && last.value() && sample.value()
                            && std::get<Real>(last.value()->data)==Real(0)-offset*Real(2)
                            && std::get<Real>(sample.value()->data)==draw
                            && auth::random_word(config.seed,1|auth::object_phase_random_domain,id,0)
                                != auth::random_word(config.seed,1|auth::turn_random_domain,id,0),
                            "SOS-42: host phase and VM draw use independent per-instance keys");
                    }
                }
                for (const auto& command : tick.value().scripts.commands) {
                    if (command.issuer!=foc::first_object_instance+pin.object) continue;
                    // EX-31: each pumped Move_To also gives the object new orders, an AI engine operation.
                    const auto* operation=command.verb==foc::ai::verb_ai && command.arguments.size()==2
                        ? std::get_if<std::string>(&command.arguments[0].data) : nullptr;
                    if (operation==nullptr || *operation!="new_orders") { actual.push_back(frame); continue; }
                    const auto* unit=std::get_if<auth::Handle>(&command.arguments[1].data);
                    if (unit!=nullptr && unit->kind==foc::handle_game_object && unit->id==pin.object) new_orders.push_back(frame);
                }
            }
            expect(actual==(legacy?pin.before:pin.after),std::string(pin.rule)+": literal old/new phased pump ticks");
            expect(new_orders==actual,std::string(pin.rule)+": EX-31: each pumped Move_To gives the object new orders");
            std::cout<<"SOS-CADENCE,"<<pin.rule<<','<<(legacy?"before":"after");
            for (const auto frame : actual) std::cout<<','<<frame;
            std::cout<<'\n';
        }
    }
}


// TL-28: every way the block of an object's order ends, against hand-made views of the completed ticks.
void order_block_ends() {
    namespace detail = foc::detail;
    constexpr std::uint64_t ordered = 10, stamp = 11;
    struct Frame {
        std::uint64_t tick{};
        std::function<void(detail::WorldView&)> change;
    };
    bool locked = false;
    foc::AiType station;
    station.type_id = 500;
    tactical::TypeId ordered_type = 0;
    const auto ends = [&](const std::string_view verb, const bool aimed, const std::vector<Frame>& frames) -> std::optional<std::uint64_t> {
        detail::Host host;
        host.types.emplace(station.type_id, &station);
        const auto view = [&](const std::uint64_t tick) {
            auto out = std::make_shared<detail::WorldView>();
            out->tick = tick;
            out->players = {{1, 1, 0, {}, {}}, {2, 2, 1, {}, {}}};
            detail::ViewUnit unit;
            unit.id = 20; unit.owner = 1; unit.order_issued = tick > ordered ? stamp : 3; unit.moving = true;
            unit.order_locked = locked; unit.type = ordered_type;
            out->units.push_back(unit);
            unit = {};
            unit.id = 30; unit.owner = 2; unit.visible_to = 3;
            out->units.push_back(unit);
            return out;
        };
        host.view = view(ordered);
        auth::ServiceReport report;
        report.tick = ordered;
        auth::ScriptCommand command;
        command.issuer = 4; command.sequence = 7; command.verb = std::string(verb);
        command.arguments = {auth::Value::number(Real(1)), auth::Value{auth::Handle{foc::handle_game_object, 20}}};
        if (aimed) command.arguments.push_back(auth::Value{auth::Handle{foc::handle_game_object, 30}});
        else for (int axis = 0; axis < 3; ++axis) command.arguments.push_back(auth::Value::number(Real(0)));
        report.commands.push_back(command);
        foc::tactical_ai_detail::take_order_blocks(host, report);
        const auto& block = host.order_blocks.at(ai::block_id(4, 7));
        for (const auto& frame : frames) {
            auto next = view(frame.tick);
            if (frame.change) frame.change(*next);
            host.view = next;
            foc::tactical_ai_detail::service_order_blocks(host);
            if (block.ended != 0) return block.ended;
        }
        return std::nullopt;
    };
    const auto unit = [](auto change) { return [change](detail::WorldView& view) { change(view.units[0]); }; };
    const auto target = [](auto change) { return [change](detail::WorldView& view) { change(view.units[1]); }; };
    const auto stopped = unit([](auto& row) { row.moving = false; });
    struct Case { const char* name; std::string_view verb; bool aimed; std::vector<Frame> frames; std::optional<std::uint64_t> end; };
    const std::vector<Case> cases{
        {"a move ends where the ship stops", foc::verb_move, false, {{11, {}}, {12, {}}, {50, {}}, {51, stopped}}, 51},
        {"a ship that has not set off in the order's first tick has not arrived", foc::verb_move, false, {{11, stopped}, {12, {}}, {13, {}}}, {}},
        {"a squadron's formation travel counts as moving", foc::verb_move, false,
            {{20, unit([](auto& row) { row.moving = false; row.formation_moving = true; })}, {21, stopped}}, 21},
        {"a turn ends with the turn", foc::verb_face, false, {{12, {}}, {20, stopped}}, 20},
        {"an attack-move of a point ends like a move", foc::verb_attack_move, false, {{12, {}}, {30, stopped}}, 30},
        {"new orders end it", foc::verb_move, false, {{12, {}}, {15, unit([](auto& row) { row.order_issued = 15; })}}, 15},
        {"a dropped order ends it", foc::verb_attack, true, {{12, {}}, {15, unit([](auto& row) { row.order_issued = 0; })}}, 15},
        {"an order the battle refused ends it", foc::verb_move, false, {{11, unit([](auto& row) { row.order_issued = 3; })}}, 11},
        {"the ship's death ends it", foc::verb_move, false, {{12, {}}, {16, [](detail::WorldView& view) { view.units.erase(view.units.begin()); }}}, 16},
        {"the ship's new owner ends it", foc::verb_move, false, {{12, {}}, {17, unit([](auto& row) { row.owner = 2; })}}, 17},
        {"the target's death ends it", foc::verb_guard, true, {{12, {}}, {18, [](detail::WorldView& view) { view.units.pop_back(); }}}, 18},
        {"the target's new owner ends it", foc::verb_attack, true, {{12, {}}, {19, target([](auto& row) { row.owner = 1; })}}, 19},
        {"a ship that stopped by a target it sees is not finished", foc::verb_attack, true, {{12, {}}, {40, stopped}, {900, stopped}}, {}},
        {"a ship that stopped with its target in the fog is", foc::verb_attack_move, true,
            {{12, {}}, {40, [](detail::WorldView& view) { view.units[0].moving = false; view.units[1].visible_to = 2; }}}, 40},
        {"an object held in place by an ability refuses the order", foc::verb_attack, true, {{11, {}}}, ordered},
        {"a target in the fog does not end it while the ship moves", foc::verb_attack, true, {{12, {}}, {40, target([](auto& row) { row.visible_to = 2; })}}, {}},
    };
    for (const auto& test : cases) {
        locked = test.end == ordered;
        expect(ends(test.verb, test.aimed, test.frames) == test.end, std::string("TL-28: ") + test.name);
    }
    locked = false;
    ordered_type = station.type_id;
    expect(ends(foc::verb_attack, true, {{11, {}}}) == ordered, "TL-28: an object that cannot move at all is not waited for");

    for (const bool accepted : {false, true}) {
        detail::Host host;
        const auto at = [&](const std::uint64_t tick, const std::uint64_t issued) {
            auto out = std::make_shared<detail::WorldView>();
            out->tick = tick;
            detail::ViewUnit unit;
            unit.id = 20; unit.owner = 1; unit.order_issued = issued; unit.moving = true;
            out->units.push_back(unit);
            unit.id = 30; unit.owner = 1;
            out->units.push_back(unit);
            host.view = out;
        };
        const auto give = [&](const std::uint64_t tick, const std::uint64_t sequence, const std::string_view verb) {
            auth::ServiceReport report;
            report.tick = tick;
            auth::ScriptCommand command;
            command.issuer = 4; command.sequence = sequence; command.verb = std::string(verb);
            command.arguments = {auth::Value::number(Real(1)), auth::Value{auth::Handle{foc::handle_game_object, 20}},
                auth::Value{auth::Handle{foc::handle_game_object, 30}}};
            report.commands.push_back(command);
            foc::tactical_ai_detail::take_order_blocks(host, report);
        };
        at(10, 3);
        give(10, 1, foc::verb_guard);
        at(12, 11);
        foc::tactical_ai_detail::service_order_blocks(host);
        give(12, 2, foc::verb_attack);
        at(13, accepted ? 13 : 11);
        foc::tactical_ai_detail::service_order_blocks(host);
        const auto& first = host.order_blocks.at(ai::block_id(4, 1));
        const auto& second = host.order_blocks.at(ai::block_id(4, 2));
        expect((first.ended != 0) == accepted && (second.ended != 0) != accepted,
            accepted ? "TL-28: an accepted attack ends the older order's block" : "TL-28: a refused attack leaves the older order's block alone");
    }
}

// TL-28: a script waits on its object's Move_To in a real battle, is saved while it waits and goes on at the same tick.
void order_block_wait() {
    namespace m = eawr::sim::math;
    const auto fixed = [](const std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    const std::map<std::string, std::string> modules{
        {"Data/Scripts/GameObject/WAITER.lua", R"lua(
function Base_Definitions() ServiceRate = 0; LastService = 0 end
function main()
    local block = Object.Move_To({400, 0, 0})
    early = block.IsFinished()
    waited = 0
    while not block.IsFinished() do waited = waited + 1; coroutine.yield(true) end
    same = block.Result() == Object
    Object.Set_Selectable(false)
    while true do coroutine.yield(true) end
end
)lua"},
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
    tactical::TacticalSetup initial;
    initial.seed = 23;
    initial.players = {{1, 1, 1, tactical::player_flag_commandable}};
    initial.units = {{10, 100, 1}};
    tactical::MotionTable motion;
    motion.profiles = {{100, fixed(2), fixed(1), fixed(1), fixed(5), fixed(1)}};
    foc::AiSetup config;
    config.seed = initial.seed;
    config.players = {{1, "REBEL", false, false, ""}};
    foc::AiType type; type.type_id = 100; type.lua_script = "WAITER"; type.locomotor = true; type.moves = true; type.selectable = true;
    config.content.types = {type};
    auto world = tactical::TacticalSession::create(initial, {}, {}, motion);
    expect(world.has_value(), "TL-28: the battle creates"); if (!world) return;
    auto session = foc::create_session(std::move(world).value(), config, modules);
    expect(session.has_value(), "TL-28: the scripted battle creates"); if (!session) return;
    const sim::InlineExecutor executor;
    std::optional<auth::ScriptedTacticalSession> control;
    std::optional<std::uint64_t> stopped, released;
    bool travelled = false;
    for (std::uint64_t frame = 1; frame <= 600 && !released; ++frame) {
        auto tick = session.value().step(executor);
        expect(tick && tick.value().scripts.diagnostics.empty(), "TL-28: the battle steps without a script fault"); if (!tick) return;
        if (control) {
            const auto other = control->step(executor);
            expect(other && other.value().state_sha256 == tick.value().state_sha256, "TL-28: the loaded battle keeps every hash");
        }
        const auto moving = session.value().world().motion_state(10);
        const bool travels = moving && moving->kind != tactical::MotionKind::none;
        travelled = travelled || travels;
        if (travelled && !travels && !stopped) stopped = frame;
        for (const auto& command : tick.value().scripts.commands) if (command.verb == foc::verb_selectable) released = frame;
        if (frame != 60) continue;
        expect(travelled && !stopped, "TL-28: the ship is under way at the save");
        const auto saved = session.value().save_scripts();
        const auto checkpoint = session.value().world().save_checkpoint_state();
        auto prepared = foc::prepare_session(config, modules);
        auto rebuilt = tactical::TacticalSession::from_replay(session.value().record(), {}, {}, motion);
        expect(saved && checkpoint && prepared && rebuilt && rebuilt.value().load_checkpoint_state(checkpoint.value()),
            "TL-28: the waiting battle saves"); if (!saved || !checkpoint || !prepared || !rebuilt) return;
        auto loaded = auth::ScriptedTacticalSession::restore(std::move(rebuilt).value(), std::move(prepared.value().scripts), saved.value());
        expect(loaded && prepared.value().bind(loaded.value()), "TL-28: the waiting battle loads"); if (!loaded) return;
        control.emplace(std::move(session).value());
        session = std::move(loaded);
        auto older = saved.value();
        if (older.native) {
            std::string text(older.native->begin(), older.native->end());
            text.replace(text.find("-v4"), 3, "-v3");
            older.native->assign(text.begin(), text.end());
        }
        auto spare = foc::prepare_session(config, modules);
        auto spare_world = tactical::TacticalSession::from_replay(control->record(), {}, {}, motion);
        if (spare && spare_world && spare_world.value().load_checkpoint_state(checkpoint.value())) {
            auto refused = auth::ScriptedTacticalSession::restore(std::move(spare_world).value(), std::move(spare.value().scripts), older);
            expect(older.native && (!refused || !spare.value().bind(refused.value())), "TL-28: an older battle save is refused");
        }
    }
    expect(stopped && released && *released == *stopped + 1, "TL-28: the script goes on when the ship has arrived");
    if (!stopped || !released || *released != *stopped + 1)
        std::cerr << "TL-28: stopped " << stopped.value_or(0) << " released " << released.value_or(0) << '\n';
}

// TL-27 (#11304): a map ship of the Neutral player flies where its object script sends it, in a battle without a story. The
// Neutral player has no command flag and no AI; the battle is saved under way and goes on with the same hashes.
void neutral_ship_orders() {
    namespace m = eawr::sim::math;
    const auto fixed = [](const std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    const std::map<std::string, std::string> modules{
        {"Data/Scripts/GameObject/WANDERER.lua", R"lua(
function Base_Definitions() ServiceRate = 0; LastService = 0 end
function main()
    local target = {400, 0, 0}
    Object.Move_To(target)
    while true do
        if Object.Get_Distance(target) < 50 then
            target = {target[1] + 400, 0, 0}
            Object.Move_To(target)
        end
        coroutine.yield(true)
    end
end
)lua"},
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
    tactical::TacticalSetup initial;
    initial.seed = 11304;
    initial.players = {{1, 1, 1, tactical::player_flag_commandable}, {4, 4, 4, 0}};
    initial.units = {{10, 100, 4}};
    tactical::MotionTable motion;
    motion.profiles = {{100, fixed(2), fixed(1), fixed(1), fixed(5), fixed(1)}};
    foc::AiSetup config;
    config.seed = initial.seed;
    config.players = {{1, "REBEL", false, false, ""}, {4, "NEUTRAL", false, false, ""}};
    config.players.back().neutral = true;
    foc::AiType type; type.type_id = 100; type.lua_script = "WANDERER"; type.locomotor = true; type.moves = true;
    config.content.types = {type};
    auto world = tactical::TacticalSession::create(initial, {}, {}, motion);
    expect(world.has_value(), "TL-27: the battle with a neutral ship creates"); if (!world) return;
    auto session = foc::create_session(std::move(world).value(), config, modules);
    expect(session.has_value(), "TL-27: the scripted battle creates"); if (!session) return;
    const sim::InlineExecutor executor;
    std::optional<auth::ScriptedTacticalSession> control;
    std::size_t orders = 0;
    for (std::uint64_t frame = 1; frame <= 300; ++frame) {
        auto tick = session.value().step(executor);
        expect(tick.has_value(), "TL-27: the battle steps"); if (!tick) return;
        for (const auto& routed : tick.value().script_input) {
            if (routed.command.verb != foc::verb_move) continue;
            ++orders;
            expect(routed.submitted && routed.key.player_id == 4, "TL-27: the neutral ship's order goes out in its owner's name");
            if (!routed.submitted) std::cerr << routed.dropped.message << '\n';
        }
        if (control) {
            const auto other = control->step(executor);
            expect(other && other.value().state_sha256 == tick.value().state_sha256, "TL-27: the loaded battle keeps every hash");
        }
        if (frame != 120) continue;
        const auto saved = session.value().save_scripts();
        const auto checkpoint = session.value().world().save_checkpoint_state();
        auto prepared = foc::prepare_session(config, modules);
        auto rebuilt = tactical::TacticalSession::from_replay(session.value().record(), {}, {}, motion);
        expect(saved && checkpoint && prepared && rebuilt && rebuilt.value().load_checkpoint_state(checkpoint.value()),
            "TL-27: the battle saves after a neutral order"); if (!saved || !checkpoint || !prepared || !rebuilt) return;
        auto loaded = auth::ScriptedTacticalSession::restore(std::move(rebuilt).value(), std::move(prepared.value().scripts), saved.value());
        expect(loaded && prepared.value().bind(loaded.value()), "TL-27: the battle loads after a neutral order"); if (!loaded) return;
        control.emplace(std::move(session).value());
        session = std::move(loaded);
    }
    expect(orders >= 2, "TL-27: the script gives the neutral ship its orders");
    const auto snapshot = session.value().world().snapshot();
    expect(snapshot->instances().size() == 1 && snapshot->instances()[0].fixed_transform.rows[0][3] > fixed(400),
        "TL-27: the neutral ship flies past its first target");
}


// FH-24a (#11903), TL-27 (#11908): in one battle a ship holds another in its tractor beam until the beam runs out, and far
// away an ion shot stuns a third until the stun ends; the scripts of the source and of the stunned ship read both states. The
// first script also makes a player an actor that has an AI and owns nothing yet, twice, and then spawns a ship for it: the AI
// takes the ship into its free store. A script that reads a wrong answer raises an error; one that read all of them
// ends with a Set_Selectable order.
void ability_effect_battle() {
    namespace m = eawr::sim::math;
    const auto whole = [](const std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    const auto at = [&](const std::int64_t x) { return m::Vec3{whole(x), {}, {}}; };
    constexpr tactical::TypeId beam_ship = 101, held_ship = 102, ion_ship = 103, stunned_ship = 104, spawned_ship = 105;
    tactical::TacticalSetup initial;
    initial.seed = 11903;
    initial.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable},
        {3, 3, 3, tactical::player_flag_commandable}};
    initial.units = {{1, beam_ship, 1, at(0), m::identity_quat(), {}}, {2, held_ship, 2, at(100), m::identity_quat(), {}},
        {3, ion_ship, 1, at(5000), m::identity_quat(), {}}, {4, stunned_ship, 2, at(5300), m::identity_quat(), {}}};
    std::vector<tactical::SensorProfile> sensors;
    tactical::DurabilityTable health;
    health.damage.emplace();
    health.damage->damage_types = 1; health.damage->armor_types = 1; health.damage->armor_mods = {whole(1)};
    health.damage->shield_recharge_frames = 90;
    tactical::CombatTable combat;
    tactical::EconomyRules economy;
    economy.players = {{1, {}, 0, true}, {2, {}, 0, true}, {3, {}, 0, true}};
    economy.footprints.push_back(tactical::FootprintProfile{spawned_ship, std::nullopt, m::Fixed{}});
    foc::AiSetup config;
    for (const auto id : {beam_ship, held_ship, ion_ship, stunned_ship, spawned_ship}) {
        sensors.push_back({id, whole(3000)});
        tactical::DurabilityProfile body;
        body.type_id = id; body.max_hull = whole(2000); body.ion_stun_effect = id == stunned_ship;
        health.profiles.push_back(body);
        tactical::CombatProfile profile;
        profile.type_id = id; profile.category_bits = id == held_ship ? 2U : 1U;
        profile.collision = tactical::CollisionBox{{whole(-20), whole(-10), whole(-10)}, {whole(20), whole(10), whole(10)}};
        if (id == ion_ship) {
            tactical::WeaponProfile gun;
            gun.range = whole(700);
            gun.min_recharge_hundredths = 300; gun.max_recharge_hundredths = 300;
            gun.pulse_count = 1; gun.pulse_delay_frames = 6;
            gun.cone_width = whole(360); gun.cone_height = whole(180);
            gun.opportunity_when_idle = true; gun.opportunity_when_targeting = true;
            gun.shot = tactical::ShotProfile{whole(1), 0, whole(25), whole(700), true, true, {}};
            gun.shot->ion_stun = tactical::IonStunShot{30, m::Fixed::from_ratio(1, 2).value(), m::Fixed::from_ratio(1, 2).value(), false, {}};
            profile.max_attack_distance = whole(700);
            profile.weapons = {gun};
        }
        combat.profiles.push_back(profile);
        foc::AiType type;
        type.type_id = id; type.selectable = true;
        config.content.types.push_back(type);
    }
    tactical::AbilityProfile beam;
    beam.kind = tactical::AbilityKind::tractor_beam;
    beam.expiration_frames = 40; beam.recharge_frames = 20000;
    beam.gui_activated_ability_name = "beam";
    tactical::SpecialAbilityProfile handler;
    handler.name = "beam"; handler.style = tactical::SpecialActivationStyle::user_input;
    handler.kind = tactical::SpecialAbilityKind::tractor_beam;
    handler.service_interval = 1; handler.beam_min_range = whole(5); handler.beam_max_range = whole(300);
    handler.filter.applicable_categories = 2;
    tactical::UnitAbilityProfile holder;
    holder.type_id = beam_ship; holder.abilities = {beam}; holder.special = {handler};
    tactical::AbilityTable abilities;
    abilities.profiles = {holder}; abilities.beam_damage_type = 0;
    tactical::MotionTable motion;
    for (const auto id : {beam_ship, held_ship}) motion.profiles.push_back({id, whole(2), whole(1), whole(1), whole(5), whole(1)});

    config.seed = initial.seed;
    config.players = {{1, "REBEL", false, false, ""}, {2, "EMPIRE", false, false, ""}, {3, "PIRATES", false, true, ""}};
    config.freestore_module = "Data/Scripts/FreeStore/ActorFree.lua";
    config.bounds = foc::AiBounds{Real(-8000), Real(8000), Real(8000), Real(-8000)};
    config.xml = {{"data/xml/gameconstants.xml", "<Root><AI_SpaceThreatDecayStep>0.05</AI_SpaceThreatDecayStep></Root>"}};
    auto& types = config.content.types;
    types[0].name = "BEAM_SHIP"; types[1].name = "HELD_SHIP"; types[2].name = "ION_SHIP"; types[3].name = "STUNNED_SHIP";
    types[4].name = "SPAWNED_SHIP"; types[4].locomotor = true; types[4].moves = true;
    types[0].abilities = {"TRACTOR_BEAM"};
    types[0].lua_script = "BEAM_PROBE"; types[3].lua_script = "STUN_PROBE";
    std::map<std::string, std::string> modules{
        {"Data/Scripts/GameObject/BEAM_PROBE.lua", R"lua(
function Base_Definitions() ServiceRate = 0 end
function check(ok, what) if not ok then error("beam probe: " .. what) end end
function main()
    local held = Find_First_Object("HELD_SHIP")
    check(held.Is_Under_Effects_Of_Ability("TRACTOR_BEAM") == false, "not held before the beam")
    local pirates = Find_Player("PIRATES")
    check(pirates.Enable_As_Actor() == nil, "the actor call answers nothing")
    check(pirates.Enable_As_Actor() == nil, "nor does a second call")
    Spawn_Unit(Find_Object_Type("SPAWNED_SHIP"), {0, 2000, 0}, pirates)
    local waited, frames = 0, 0
    while not held.Is_Under_Effects_Of_Ability("TRACTOR_BEAM") do
        waited = waited + 1
        check(waited < 20, "the beam never held")
        coroutine.yield(true)
    end
    while held.Is_Under_Effects_Of_Ability("TRACTOR_BEAM") do
        frames = frames + 1
        check(frames < 60, "the beam never let go")
        check(held.Is_Under_Effects_Of_Ability("Tractor_Beam") == true, "any letter case")
        check(held.Is_Under_Effects_Of_Ability("ION_CANNON_SHOT") == false, "a beam is no ion stun")
        check(Object.Is_Under_Effects_Of_Ability("TRACTOR_BEAM") == false, "the source is not held")
        coroutine.yield(true)
    end
    check(frames > 20, "held while the beam was on")
    Object.Set_Selectable(false)
    while true do coroutine.yield(true) end
end
)lua"},
        {"Data/Scripts/GameObject/STUN_PROBE.lua", R"lua(
function Base_Definitions() ServiceRate = 0 end
function check(ok, what) if not ok then error("stun probe: " .. what) end end
function main()
    local waited, frames = 0, 0
    check(Object.Is_Under_Effects_Of_Ability("ION_CANNON_SHOT") == false, "not stunned before the shot")
    while not Object.Is_Under_Effects_Of_Ability("ION_CANNON_SHOT") do
        waited = waited + 1
        check(waited < 300, "never stunned")
        coroutine.yield(true)
    end
    while Object.Is_Under_Effects_Of_Ability("ion_cannon_shot") do
        frames = frames + 1
        check(frames < 40, "the stun never ended")
        check(Object.Is_Under_Effects_Of_Ability("TRACTOR_BEAM") == false, "an ion stun is no beam")
        coroutine.yield(true)
    end
    check(frames > 20, "stunned for its frames")
    Object.Set_Selectable(false)
    while true do coroutine.yield(true) end
end
)lua"},
        {"Data/Scripts/FreeStore/ActorFree.lua",
            "function Base_Definitions() ServiceRate=0; UnitServiceRate=0; seen=0 end\n"
            "function main() while true do coroutine.yield(true) end end\n"
            "function FreeStoreService() end\n"
            "function On_Unit_Service(object) seen=seen+1 end\n"},
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"},
        {"Data/Scripts/Library/PGBaseDefinitions.lua", ""}};
    for (const auto name : {"PGCommands", "PGBase", "PGDebug", "PGEvents", "PGTaskForce"})
        modules.emplace(std::string("Data/Scripts/Library/") + name + ".lua", "");
    std::vector<std::string> golden;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const std::string on = " on " + std::to_string(workers) + " workers";
        auto world = tactical::TacticalSession::create(initial, sensors, health, motion, std::nullopt, combat, {}, abilities, economy);
        expect(world.has_value(), "FH-24a: the effect battle creates");
        if (!world) { std::cerr << world.error().message << '\n'; return; }
        auto session = foc::create_session(std::move(world).value(), config, modules);
        expect(session.has_value(), "FH-24a: the scripted effect battle creates");
        if (!session) { std::cerr << session.error().message << '\n'; return; }
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        std::set<std::uint64_t> finished;
        // The beam is switched on by its player's order: a targeted beam is not switched from Lua.
        const std::vector<tactical::PlayerCommand> order{{{5, 1, 0}, {1}, tactical::AbilityPayload{
            tactical::AbilityKind::tractor_beam, tactical::AbilityAction::activate, 2}}};
        for (unsigned frame = 0; frame < 360; ++frame) {
            const auto tick = frame == 5 ? session.value().step(executor, order) : session.value().step(executor);
            expect(tick.has_value(), "FH-24a: the effect battle steps" + on);
            if (!tick) { std::cerr << tick.error().message << '\n'; return; }
            hashes.push_back(tick.value().state_sha256);
            for (const auto& row : tick.value().scripts.diagnostics) {
                expect(false, "FH-24a, TL-27: the scripts leave no note and no fault" + on);
                std::cerr << row.message << '\n';
            }
            for (const auto& command : tick.value().scripts.commands)
                if (command.verb == foc::verb_selectable) finished.insert(command.issuer);
        }
        expect(finished == std::set<std::uint64_t>{foc::first_object_instance + 1, foc::first_object_instance + 4},
            "FH-24a: both scripts read the right answers to their end" + on);
        const auto saved = session.value().save_scripts();
        auto inspect = foc::prepare_session(config, modules);
        const bool readable = saved && inspect && inspect.value().scripts.load(saved.value().scheduler);
        expect(readable, "TL-27: the free store's state reads back" + on);
        if (readable) {
            const auto seen = inspect.value().scripts.read_global(foc::freestore_instance(3), "seen");
            const auto* count = seen && seen.value() ? std::get_if<Real>(&seen.value()->data) : nullptr;
            expect(count && *count > Real(0), "TL-27: the actor's battle AI still runs and takes the spawned ship into its free store" + on);
        }
        if (golden.empty()) golden = hashes;
        expect(hashes == golden, "FH-24a: the battle is the same" + on);
    }
}

// SOS-T1 (legacy #9571): a station's object script reads its owner's tech level and pays from the wallet inside the
// object turn; the debit is in the ledger when that tick's world step ends, and a replay applies it at the same seam.
void object_turn_wallet_contracts() {
    namespace m = eawr::sim::math;
    const auto credits = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    const std::string source = R"LUA(
function Base_Definitions() ServiceRate=0; LastService=0; paid=false end
function main()
    while true do
        local owner = Object.Get_Owner()
        if not paid and owner.Get_Tech_Level() >= 3 and owner.Get_Credits() > 10000 then
            owner.Give_Money(-10000)
            paid = true
        end
        coroutine.yield(true)
    end
end
)LUA";
    tactical::TacticalSetup setup;
    setup.seed = 9571;
    setup.players = {{1,1,1,tactical::player_flag_commandable}, {2,2,2,tactical::player_flag_commandable}};
    setup.units = {{10,100,1}, {20,100,2}};
    tactical::EconomyRules economy;
    for (const auto id : {1, 2}) {
        tactical::EconomyPlayer player;
        player.player = static_cast<tactical::PlayerId>(id);
        player.credits = credits(25000);
        player.ai = true;
        player.start_tech = id == 1 ? 3U : 1U;
        player.max_tech = 5U;
        economy.players.push_back(player);
    }
    foc::AiSetup config;
    config.seed = setup.seed;
    config.players = {{1,"EMPIRE",false,false,""}, {2,"REBEL",false,false,""}};
    foc::AiType type; type.type_id = 100; type.lua_script = "WALLET_PROBE";
    config.content.types = {type};
    const std::map<std::string,std::string> modules{
        {"Data/Scripts/GameObject/WALLET_PROBE.lua", source},
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
    std::vector<std::string> reference;
    for (const unsigned workers : {1U,2U,4U,8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = tactical::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, economy);
        expect(world.has_value(), "SOS-T1: wallet world creates");
        if (!world) return;
        auto session = foc::create_session(std::move(world).value(), config, modules);
        expect(session.has_value(), "SOS-T1: wallet object session creates");
        if (!session) return;
        std::vector<std::string> hashes;
        bool paid = false;
        for (unsigned frame = 0; frame < 5; ++frame) {
            auto result = session.value().step(executor);
            expect(result.has_value(), "SOS-T1: the object turn completes");
            if (!result) { std::cerr << result.error().message << '\n'; return; }
            expect(result.value().scripts.diagnostics.empty(), "SOS-T1: the tech read and the debit raise no script fault");
            hashes.push_back(result.value().world.state_sha256);
            const auto ledgers = session.value().world().ledgers();
            if (!result.value().world.object_turn.empty() && !paid) {
                paid = true;
                expect(result.value().world.object_turn.size() == 1 && ledgers[0].credits == credits(15000),
                    "SOS-T1: the debit lands in the tick whose object turn asked for it");
            }
            expect(ledgers[1].credits == credits(25000), "SOS-T1: each owner reads its own tech level");
        }
        expect(paid && session.value().world().ledgers()[0].credits == credits(15000), "SOS-T1: the station pays once");
        auto replay = tactical::TacticalSession::from_replay(session.value().record(), {}, {}, {}, std::nullopt, {}, {}, {}, economy);
        expect(replay.has_value(), "SOS-T1: wallet replay creates");
        if (!replay) return;
        for (const auto& hash : hashes) {
            const auto tick = replay.value().step(executor);
            expect(tick && tick.value().state_sha256 == hash, "SOS-T1: the replay applies the debit at the same seam");
        }
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "SOS-T1: 1/2/4/8 workers agree");
    }
}

// FD-87, FSC-95: an upgrade that completes in tick t's build queue raises the tech level after t's object scripts have read it,
// so a station script sees the old level at t and the new one at t+1.
void object_turn_tech_read_contracts() {
    namespace m = eawr::sim::math;
    const auto credits = [](std::int64_t value) { return m::Fixed::from_integer(value).value(); };
    constexpr tactical::TypeId station = 100, research = 50;
    tactical::TacticalSetup setup;
    setup.seed = 9571;
    setup.players = {{1,1,1,tactical::player_flag_commandable}, {2,2,2,tactical::player_flag_commandable}};
    setup.units = {{10,station,1}, {20,station,2}};
    tactical::EconomyRules economy;
    for (const auto id : {1U, 2U}) {
        tactical::EconomyPlayer player;
        player.player = static_cast<tactical::PlayerId>(id);
        player.credits = credits(1000);
        player.start_tech = 1;
        player.max_tech = 5;
        economy.players.push_back(player);
    }
    economy.menus = {{station, 1, {{research, tactical::BuildKind::upgrade, tactical::BuildQueue::upgrades, credits(100), 4, 4, 0, true}}}};
    economy.upgrades = {{research, false, true, 0, {}}};
    foc::AiSetup config;
    config.seed = setup.seed;
    config.players = {{1,"EMPIRE",false,false,""}, {2,"REBEL",false,false,""}};
    foc::AiType type; type.type_id = station; type.lua_script = "TECH_PROBE";
    config.content.types = {type};
    const std::map<std::string,std::string> modules{
        {"Data/Scripts/GameObject/TECH_PROBE.lua", R"LUA(
function Base_Definitions() ServiceRate=0; LastService=0 end
function main()
    while true do
        local owner = Object.Get_Owner()
        owner.Give_Money(-owner.Get_Tech_Level())
        coroutine.yield(true)
    end
end
)LUA"},
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
    std::vector<std::string> reference;
    for (const unsigned workers : {1U,2U,4U,8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = tactical::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, economy);
        expect(world.has_value(), "FD-87: the tech world creates");
        if (!world) return;
        auto session = foc::create_session(std::move(world).value(), config, modules);
        expect(session.has_value(), "FD-87: the tech session creates");
        if (!session) return;
        std::vector<std::string> hashes;
        int raised = 0, rises = 0;
        for (int frame = 0; frame < 16; ++frame) {
            std::vector<tactical::PlayerCommand> input;
            if (frame == 5) input.push_back({{session.value().world().completed_tick(), 1, 0}, {10}, tactical::BuyPayload{research}});
            const auto ledgers = [&] {
                const auto rows = session.value().world().ledgers();
                return std::vector<tactical::PlayerEconomy>(rows.begin(), rows.end());
            };
            const auto wallets = ledgers();
            auto result = session.value().step(executor, input);
            expect(result.has_value() && result.value().scripts.diagnostics.empty(), "FD-87: the object turn completes");
            if (!result) { std::cerr << result.error().message << '\n'; return; }
            hashes.push_back(result.value().world.state_sha256);
            const auto after = ledgers();
            if (after[0].tech_level != wallets[0].tech_level) { raised = frame; ++rises; }
            // The debit lands in the tick of the read (SOS-T1), so each tick's cost is the level the script read in it.
            if (frame < 3) continue;
            const auto paid = [&](const std::size_t owner) { return (wallets[owner].credits.raw() - after[owner].credits.raw()) / m::Fixed::scale; };
            const std::int64_t price = frame == 5 ? 100 : 0;
            expect(paid(0) == price + wallets[0].tech_level, "FD-87: at tick " + std::to_string(frame)
                + " the script reads the level from before the build queue: paid " + std::to_string(paid(0)) + ", level "
                + std::to_string(wallets[0].tech_level) + " before and " + std::to_string(after[0].tech_level) + " after");
            expect(paid(1) == 1, "FD-87: the other player's station keeps reading its own level");
        }
        expect(rises == 1 && raised > 5 && raised < 15 && session.value().world().ledgers()[0].tech_level == 2,
            "FD-87: the upgrade completed once, with ticks left that read the new level");
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "FD-87: 1/2/4/8 workers agree");
    }
}

void production_object_turns() {
    const std::string source = R"LUA(
root_ran=0
function Root() assert(Object.Is_Valid()); root_ran=root_ran+1 end
Create_Thread('Root')
function Base_Definitions() assert(Object==nil); ServiceRate=0; LastService=0; calls=0 end
function main()
    while true do
        calls=calls+1
        Object.Activate_Ability('INVULNERABILITY', true)
        Object.Move_To({calls, 0, 0})
        coroutine.yield(true)
    end
end
)LUA";
    tactical::TacticalSetup setup;
    setup.seed = 5678;
    setup.players = {{1,1,1,tactical::player_flag_commandable}, {2,2,2,tactical::player_flag_commandable}};
    setup.units = {{10,100,1}, {20,101,2}};
    tactical::AbilityProfile invulnerable;
    invulnerable.kind = tactical::AbilityKind::invulnerability;
    invulnerable.expiration_frames = 1;
    invulnerable.recharge_frames = 1;
    tactical::AbilityTable abilities;
    abilities.profiles = {{100, {invulnerable}, false}};
    foc::AiSetup config;
    config.seed = setup.seed;
    config.players = {{1,"REBEL",false,false,""}, {2,"EMPIRE",false,false,""}};
    foc::AiType type; type.type_id=100; type.lua_script="RENAMED_TURN_PROBE";
    config.content.types = {type};
    const std::map<std::string,std::string> modules{
        {"Data/Scripts/GameObject/RENAMED_TURN_PROBE.lua", source},
        {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
    const auto fresh_world = [&] { return tactical::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, abilities); };
    std::vector<std::string> reference;
    const ReverseObjectTurns reverse;
    for (const unsigned workers : {1U,2U,4U,8U,0U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers == 0 ? 1U : workers);
        const sim::PartitionExecutor& executor = workers == 0 ? static_cast<const sim::PartitionExecutor&>(reverse) : pool;
        auto session = foc::create_session(std::move(fresh_world()).value(), config, modules);
        expect(session.has_value(), "SOS-42: production turn provider installs");
        if (!session) return;
        std::vector<std::string> hashes, world_hashes;
        std::optional<auth::ScriptedTacticalSession> uninterrupted;
        const eawr::platform::ThreadWorkerAdapter continuation(workers == 8 ? 2U : 8U);
        for (unsigned frame=0; frame<9; ++frame) {
            auto tick = session.value().step(frame > 4 ? static_cast<const sim::PartitionExecutor&>(continuation) : executor);
            expect(tick.has_value(), "SOS-42: production object turn completes");
            if (!tick) { std::cerr << tick.error().message << '\n'; return; }
            if (uninterrupted) {
                auto control_tick=uninterrupted->step(executor);
                expect(control_tick && control_tick.value().world.state_sha256==tick.value().world.state_sha256,
                    "SOS-43: restored world effects equal uninterrupted continuation on another worker count");
                expect(control_tick && control_tick.value().state_sha256==tick.value().state_sha256,
                    "SOS-43: restored script state equals uninterrupted continuation on another worker count");
            }
            expect(tick.value().scripts.diagnostics.empty(), "SOS-42: production bindings have no stale-read fault");
            hashes.push_back(tick.value().state_sha256);
            world_hashes.push_back(tick.value().world.state_sha256);
            if (frame == 0) expect(tick.value().world.object_turn.empty(), "SOS-30: initial barrier creates threads without pumping");
            if (frame == 1) {
                expect(tick.value().world.object_turn.size() == 1 && tick.value().world.object_turn[0].reason == tactical::RejectReason::none,
                    "SOS-15: first activation lands at tick 1, one tick before the previous bridge route");
                // EX-31: the waiting Move_To comes with its new_orders operation for the object.
                expect(tick.value().script_input.empty() && session.value().pending_script_commands() == 2,
                    "SOS-42: ability uses commit now while Move_To waits for the next tick");
            }
            if (frame == 4) {
                auto saved = session.value().save_scripts();
                auto checkpoint = session.value().world().save_checkpoint_state();
                auto world = tactical::TacticalSession::from_replay(session.value().record(), {}, {}, {}, std::nullopt, {}, {}, abilities);
                auto prepared = foc::prepare_session(config, modules);
                expect(saved && checkpoint && world && prepared, "SOS-43: turn barrier checkpoint captures both owners");
                if (!saved || !checkpoint || !world || !prepared) return;
                auto loaded = world.value().load_checkpoint_state(checkpoint.value());
                expect(loaded.has_value(), "SOS-43: turn world restores");
                if (!loaded) { std::cerr << loaded.error().message << '\n'; return; }
                auto rebuilt = auth::ScriptedTacticalSession::restore(std::move(world).value(), std::move(prepared.value().scripts), saved.value());
                if (!rebuilt) { expect(false,"SOS-43: bridge restore"); return; }
                const auto before_bind=rebuilt.value().save_scripts();
                const auto compare_restore=[](std::string_view stage,const std::string& before,const std::string& after) {
                    if (before==after) return;
                    std::size_t offset{};
                    while (offset<std::min(before.size(),after.size()) && before[offset]==after[offset]) ++offset;
                    std::cout<<"SOS-RESTORE-DELTA,"<<stage<<','<<before.size()<<','<<after.size()<<','<<offset;
                    for (std::size_t index=offset;index<std::min(offset+24,std::min(before.size(),after.size()));++index)
                        std::cout<<','<<static_cast<unsigned>(static_cast<unsigned char>(before[index]))
                            <<':'<<static_cast<unsigned>(static_cast<unsigned char>(after[index]));
                    std::cout<<'\n';
                };
                expect(!before_bind && before_bind.error().code==auth::codes::load_rejected,
                    "SOS-43: a battle whose script waits on a move (TL-28) saves again only once its host is bound");
                expect(bool(prepared.value().bind(rebuilt.value())), "SOS-43: fresh host derives due set from restored Lua");
                const auto after_bind=rebuilt.value().save_scripts();
                expect(after_bind.has_value(),"SOS-43: rebound scheduler saves");
                if (!after_bind) return;
                compare_restore("bind",saved.value().scheduler,after_bind.value().scheduler);
                expect(after_bind.value().scheduler == saved.value().scheduler, "SOS-43: rebuild never initializes twice");
                uninterrupted.emplace(std::move(session).value());
                session = std::move(rebuilt);
            }
        }
        auto recording = session.value().record();
        expect(recording.object_turns.size() >= 3 && recording.object_turns.front().tick == 1,
            "SOS-15/42: object-turn activations are retained in the world replay");
        auto replayed = tactical::TacticalSession::from_replay(recording, {}, {}, {}, std::nullopt, {}, {}, abilities);
        expect(replayed.has_value(), "SOS-42: world-only replay loads without a provider");
        if (!replayed) return;
        for (std::size_t frame=0; frame<world_hashes.size(); ++frame) {
            auto tick = replayed.value().step(executor);
            expect(tick && tick.value().state_sha256 == world_hashes[frame], "SOS-42: record reproduces every same-turn world effect");
        }
        if (reference.empty()) reference=hashes;
        else expect(reference == hashes, "SOS-42/43: 1/2/4/8 and reverse partitions produce equal turn states");
    }
    {
        // A cancellation follows a same-turn activation through the production object seam and its replay.
        auto cancel_config = config;
        cancel_config.content.types.front().abilities = {"INVULNERABILITY"};
        const std::map<std::string,std::string> cancel_modules{
            {"Data/Scripts/GameObject/RENAMED_TURN_PROBE.lua",
                "function Base_Definitions() ServiceRate=0; LastService=0 end\n"
                "function main() Object.Activate_Ability('INVULNERABILITY',true); "
                "Object.Cancel_Ability('INVULNERABILITY'); coroutine.yield(true) end"},
            {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
        std::vector<std::string> cancel_reference;
        for (const unsigned workers : {1U,2U,4U,8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto session = foc::create_session(std::move(fresh_world()).value(), cancel_config, cancel_modules);
            expect(session.has_value(), "ability cancel: production object session creates");
            if (!session) return;
            std::vector<std::string> hashes;
            for (unsigned frame = 0; frame < 5; ++frame) {
                auto tick = session.value().step(executor);
                expect(tick.has_value(), "ability cancel: object turn steps");
                if (!tick) return;
                expect(tick.value().scripts.diagnostics.empty(), "ability cancel: no binding diagnostic");
                hashes.push_back(tick.value().world.state_sha256);
                if (frame == 1) {
                    const auto state = session.value().world().ability_state(10);
                    expect(tick.value().world.object_turn.size() == 2 && state && !state->slots.front().active,
                        "ability cancel: same-turn activation then cancellation leaves the slot inactive");
                }
            }
            auto replay = tactical::TacticalSession::from_replay(session.value().record(), {}, {}, {}, std::nullopt, {}, {}, abilities);
            expect(replay.has_value(), "ability cancel: replay creates");
            if (!replay) return;
            for (const auto& hash : hashes) {
                const auto tick = replay.value().step(executor);
                expect(tick && tick.value().state_sha256 == hash, "ability cancel: replay preserves every world hash");
            }
            if (cancel_reference.empty()) cancel_reference = hashes;
            else expect(cancel_reference == hashes, "ability cancel: 1/2/4/8 workers agree");
        }
    }
    {
        auto reset_abilities = abilities;
        auto& profile = reset_abilities.profiles.front().abilities.front();
        profile.expiration_frames = 30;
        profile.recharge_frames = 90;
        tactical::AbilityProfile turbo;
        turbo.kind = tactical::AbilityKind::turbo;
        turbo.expiration_frames = 1;
        turbo.recharge_frames = 90;
        reset_abilities.profiles.front().abilities.push_back(turbo);
        auto reset_config = config;
        reset_config.content.types.front().abilities = {"INVULNERABILITY", "TURBO"};
        const std::map<std::string,std::string> reset_modules{
            {"Data/Scripts/GameObject/RENAMED_TURN_PROBE.lua",
                "function Base_Definitions() ServiceRate=0; LastService=0 end\n"
                "function main() Object.Activate_Ability('INVULNERABILITY',true); "
                "Object.Reset_Ability_Counter(); coroutine.yield(true) end"},
            {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
        std::vector<std::string> reference_reset;
        for (const unsigned workers : {1U,2U,4U,8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto world = tactical::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, reset_abilities);
            expect(world.has_value(), "reset counters: world creates");
            if (!world) return;
            const tactical::PlayerCommand activate{{0,1,0}, {10},
                tactical::AbilityPayload{tactical::AbilityKind::turbo, tactical::AbilityAction::activate}};
            expect(world.value().submit(activate).has_value(), "reset counters: cooldown setup submits");
            auto session = foc::create_session(std::move(world).value(), reset_config, reset_modules);
            expect(session.has_value(), "reset counters: object session creates");
            if (!session) return;
            std::vector<std::string> hashes;
            for (unsigned frame = 0; frame < 4; ++frame) {
                auto result = session.value().step(executor);
                expect(result.has_value(), "reset counters: object turn steps");
                if (!result) return;
                expect(result.value().scripts.diagnostics.empty(), "reset counters: no script fault");
                hashes.push_back(result.value().world.state_sha256);
                if (frame == 1) {
                    const auto state = session.value().world().ability_state(10);
                    expect(result.value().world.object_turn.size() == 2 && state && state->slots.front().active
                        && state->slots[1].ready_tick == 2,
                        "reset counters: same-turn reset preserves active mode and leaves one frame");
                    expect(state && !state->slots[1].active && !tactical::ability_ready(turbo, state->slots[1], {}, 1),
                        "reset counters: an inactive ability is not ready in the reset frame");
                }
                if (frame == 2) {
                    const auto state = session.value().world().ability_state(10);
                    expect(state && tactical::ability_ready(turbo, state->slots[1], {}, 2),
                        "reset counters: the inactive ability is ready on the next frame");
                }
            }
            auto replay = tactical::TacticalSession::from_replay(session.value().record(), {}, {}, {}, std::nullopt, {}, {}, reset_abilities);
            expect(replay.has_value(), "reset counters: replay creates");
            if (!replay) return;
            for (const auto& hash : hashes) {
                const auto tick = replay.value().step(executor);
                expect(tick && tick.value().state_sha256 == hash, "reset counters: replay preserves every world hash");
            }
            if (reference_reset.empty()) reference_reset = hashes;
            else expect(reference_reset == hashes, "reset counters: worker counts agree");
        }
    }
    {
        foc::detail::Host host;
        auto world=fresh_world();host.world=&world.value();host.snapshot=world.value().snapshot();
        host.view=foc::detail::build_view(world.value(),*host.snapshot);
        foc::ai::TacticalWorld capabilities(host);host.in_object_turn=true;
        const std::vector<std::function<void()>> reads{
            [&] { static_cast<void>(host.economy(1)); },
            [&] { static_cast<void>(capabilities.account(1)); },
            [&] { static_cast<void>(capabilities.pads()); },
            [&] { static_cast<void>(capabilities.arriving(10)); },
            [&] { static_cast<void>(capabilities.build_allowed(1,10,100)); },
            [&] { static_cast<void>(capabilities.build_option(1,10,100)); },
            [&] { static_cast<void>(capabilities.production_counts(1,100)); },
            [&] { static_cast<void>(capabilities.construction_allowed(1,10)); },
            [&] { static_cast<void>(capabilities.constructing_for(10,1)); },
            [&] { static_cast<void>(capabilities.next_entity_id()); },
            [&] { static_cast<void>(capabilities.reinforcement_search_result(1,1)); },
            [&] { static_cast<void>(capabilities.events()); },
            [&] { static_cast<void>(capabilities.combat_events()); }};
        for (const auto& read : reads) {
            host.rejected_turn_read.store(false);read();
            expect(host.rejected_turn_read.load(),"SOS-42: dynamic capability rejects stale reads independently of the Lua API name");
        }
        host.rejected_turn_read.store(false);
        static_cast<void>(capabilities.view());static_cast<void>(capabilities.players());
        static_cast<void>(capabilities.economy());static_cast<void>(capabilities.completed_tick());
        expect(!host.rejected_turn_read.load(),"SOS-42: immutable rules and staged rows stay readable");
    }
    // Dynamic completed-world queries must diagnose rather than silently read t-1.
    const sim::InlineExecutor executor;
    // A protected call cannot suspend into the serial round, so the player-filtered search still trips there.
    for (const auto* query : {"assert(pcall(Find_Nearest,Object,Object.Get_Owner(),false))"}) {
        auto guarded_modules = modules;
        guarded_modules["Data/Scripts/GameObject/RENAMED_TURN_PROBE.lua"] =
            std::string("function Base_Definitions() ServiceRate=0 end\n")
            + "function main() Object.Activate_Ability('INVULNERABILITY',true); " + query + " end";
        auto guarded = foc::create_session(std::move(fresh_world()).value(), config, guarded_modules);
        expect(guarded && guarded.value().step(executor), "SOS-42: tripwire instance initializes");
        if (!guarded) return;
        auto tick = guarded.value().step(executor);
        expect(tick && !tick.value().scripts.diagnostics.empty() && guarded.value().record().object_turns.empty(),
            "SOS-42: stale-read tripwire faults the instance and drops its entire turn output");
    }
    // MAT-23: a direct player-filtered search waits for the serial round and answers there.
    {
        auto serial_modules = modules;
        serial_modules["Data/Scripts/GameObject/RENAMED_TURN_PROBE.lua"] =
            "function Base_Definitions() ServiceRate=0 end\n"
            "function main() Find_Nearest(Object,Object.Get_Owner(),false) Object.Activate_Ability('INVULNERABILITY',true) end";
        auto session = foc::create_session(std::move(fresh_world()).value(), config, serial_modules);
        expect(session && session.value().step(executor), "MAT-23: serial search instance initializes");
        if (!session) return;
        auto tick = session.value().step(executor);
        expect(tick && tick.value().scripts.diagnostics.empty() && !session.value().record().object_turns.empty(),
            "MAT-23: the search in an object turn is no tripwire and the thread runs on");
    }
    {
        auto host=std::make_shared<foc::detail::Host>();
        auto view=std::make_shared<foc::detail::WorldView>();
        foc::AiType held;held.type_id=100;held.lua_script="UNADMITTED_TURN";
        host->setup.content.types={held};host->types.emplace(100,&host->setup.content.types.front());
        foc::detail::ViewUnit object;object.id=10;object.type=100;object.owner=1;
        tactical::AbilityStatus ability;ability.kind=tactical::AbilityKind::buzz_droids;ability.ready=true;
        object.abilities={ability};view->units={object};host->view=view;
        auth::ModuleManifest manifest;
        expect(bool(manifest.add("Data/Scripts/GameObject/UNADMITTED_TURN.lua",
            "function Base_Definitions() ServiceRate=0 end\nfunction main() Object.Activate_Ability('BUZZ_DROIDS',{0,0,0}) end")),
            "SOS-45: arbitrary module for an unadmitted turn handler");
        auth::SessionConfig script_config;script_config.tick_duration={1,30};script_config.script_directories={"Data/Scripts/GameObject/"};
        auto scripts=auth::ScriptScheduler::create(script_config,std::move(manifest));
        std::vector<eawr::core::Diagnostic> errors;
        foc::tactical_ai_detail::register_globals(scripts.value(),host,errors);
        foc::tactical_ai_detail::register_methods(scripts.value(),host,errors);
        std::uint64_t sequence{};std::uint32_t active{},pumps{};std::vector<auth::ScriptDiagnostic> diagnostics;
        expect(errors.empty() && foc::tactical_ai_detail::service_objects(executor,host,scripts.value(),sequence,diagnostics,active,pumps),
            "SOS-45: arbitrary turn module attaches");
        expect(bool(scripts.value().service(executor)),"SOS-45: arbitrary turn module initializes");
        host->in_object_turn=true;view->tick=1;sequence=0;
        expect(bool(foc::tactical_ai_detail::service_objects(executor,host,scripts.value(),sequence,diagnostics,active,pumps)),
            "SOS-45: arbitrary turn module becomes due");
        auto report=scripts.value().service_turn(executor,{foc::first_object_instance+10});
        expect(report && report.value().commands.empty() && std::any_of(report.value().diagnostics.begin(),report.value().diagnostics.end(),
            [](const auto& diagnostic) { return diagnostic.code==auth::codes::unsupported_api; }),
            "SOS-45: unadmitted ability handler is exposed for every module instead of silently dropping a ready use");
    }

}


// HA-03 (#12781): the object service tells the goals whose attached script has ended, in ascending object order, the same at
// every worker count and after a load. An object without a script and one whose script still runs are not listed.
static void ended_object_script_contracts() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto host = std::make_shared<foc::detail::Host>();
        auto view = std::make_shared<foc::detail::WorldView>();
        host->view = view;
        foc::AiType ends; ends.type_id = 100; ends.lua_script = "Ends";
        foc::AiType runs; runs.type_id = 101; runs.lua_script = "Runs";
        foc::AiType plain; plain.type_id = 102;
        host->setup.content.types = {ends, runs, plain};
        for (const auto& type : host->setup.content.types) host->types.emplace(type.type_id, &type);
        for (const auto& [id, type] : {std::pair{10U, 100U}, std::pair{20U, 101U}, std::pair{30U, 102U}, std::pair{40U, 100U}}) {
            foc::detail::ViewUnit unit; unit.id = id; unit.type = type; unit.owner = 1;
            view->units.push_back(unit);
        }
        const auto make_scripts = [&] {
            auth::ModuleManifest modules;
            expect(modules.add("Data/Scripts/GameObject/ENDS.lua", "function Base_Definitions() ServiceRate=0 end; function main() end").has_value()
                && modules.add("Data/Scripts/GameObject/RUNS.lua",
                    "function Base_Definitions() ServiceRate=0 end; function main() while true do coroutine.yield(true) end end").has_value(),
                "HA-03: object script modules");
            auth::SessionConfig config; config.tick_duration = {1, 30};
            auto created = auth::ScriptScheduler::create(config, std::move(modules));
            if (!created) throw std::runtime_error(created.error().message);
            return std::move(created).value();
        };
        auto scripts = make_scripts();
        const auto prepare = [&] {
            std::uint64_t sequence = 0;
            std::uint32_t active = 0, pumps = 0;
            std::vector<auth::ScriptDiagnostic> diagnostics;
            expect(foc::tactical_ai_detail::service_objects(executor, host, scripts, sequence, diagnostics, active, pumps).has_value()
                && diagnostics.empty(), "HA-03: object service");
        };
        prepare();
        expect(host->ended_object_scripts.empty(), "HA-03: a script attached this tick counts as running");
        const auto service = [&] {
            auth::ServiceOptions options; options.host_paced = [](std::uint64_t) { return true; };
            expect(scripts.service(executor, options).has_value(), "HA-03: script service");
            view->tick = scripts.completed_tick() + 1;
        };
        for (int frame = 0; frame < 4; ++frame) {
            service();
            prepare();
        }
        const std::vector<sim::EntityId> expected{10, 40};
        expect(host->ended_object_scripts == expected, "HA-03: the objects whose script ended are listed");
        service(); // the pumps of this tick are used before the save
        auto saved = scripts.save(executor);
        auto fresh = make_scripts();
        expect(saved && fresh.load(saved.value()).has_value(), "HA-03: the scheduler restores");
        scripts = std::move(fresh);
        host->ended_object_scripts.clear();
        prepare();
        expect(host->ended_object_scripts == expected, "HA-03: a load gives the same list");
    }
}

void object_script_contracts() {
    ended_object_script_contracts();
    // MAT-23: a map marker that is no unit runs the object script of its setup entry, once the root is mounted; an entry
    // without a position is a physical object and runs none, and a missing root only loses the attachment.
    {
        tactical::TacticalSetup initial;
        initial.seed = 720;
        initial.players = {{1, 1, 1, tactical::player_flag_commandable}};
        initial.units = {{10, 100, 1}};
        foc::AiSetup config;
        config.seed = initial.seed;
        config.players = {{1, "FIRST", false, false, ""}};
        foc::AiType ship; ship.type_id = 100; ship.name = "SHIP";
        config.content.types = {ship};
        foc::AiHintObject marker;
        marker.type = 5; marker.entity = foc::hint_object_namespace | 1U;
        marker.position = sim::math::Vec3{}; marker.lua_script = "MenuMarker";
        foc::AiHintObject physical = marker;
        physical.entity = 10; physical.position.reset();
        foc::AiHintObject missing = marker;
        missing.entity = foc::hint_object_namespace | 2U; missing.lua_script = "MissingMarker";
        config.hint_objects = {marker, physical, missing};
        const std::map<std::string, std::string> modules{
            {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={} FriendlyContrastTypes={} end"},
            {"Data/Scripts/GameObject/MenuMarker.lua",
                "function Base_Definitions() ServiceRate=0 end\n"
                "function main() assert(Object.Is_Valid()) error('menu marker ran') end"}};
        auto prepared = foc::prepare_session(config, modules);
        auto world = tactical::TacticalSession::create(initial);
        expect(prepared && world && prepared.value().load_notes.size() == 1, "MAT-23: the marker root is mounted, the missing one noted");
        if (!prepared || !world) return;
        auto session = auth::ScriptedTacticalSession::create(std::move(world).value(), std::move(prepared.value().scripts));
        if (!session || !prepared.value().bind(session.value())) { expect(false, "MAT-23: scripted session binds"); return; }
        const sim::InlineExecutor executor;
        std::size_t ran = 0;
        for (unsigned frame = 0; frame < 5; ++frame) {
            const auto tick = session.value().step(executor);
            if (!tick) { expect(false, "MAT-23: the battle advances"); return; }
            for (const auto& diagnostic : tick.value().scripts.diagnostics)
                if (diagnostic.message.find("menu marker ran") != std::string::npos) ++ran;
        }
        expect(ran == 1, "MAT-23: the marker's script runs once, on the marker itself");
    }
    // SOS-46: production session creation keeps an unscripted object alongside
    // a working scripted control; the omission is immutable across worker counts.
    {
        tactical::TacticalSetup initial;
        initial.seed = 718;
        initial.players = {{1, 1, 1, tactical::player_flag_commandable}};
        initial.units = {{10, 100, 1}, {20, 101, 1}};
        foc::AiSetup config;
        config.seed = initial.seed;
        config.players = {{1, "FIRST", false, false, ""}};
        foc::AiType missing; missing.type_id = 100; missing.name = "MISSING_OWNER"; missing.lua_script = "MissingObjectRoot";
        foc::AiType unused = missing; unused.type_id = 102; unused.name = "UNPLACED_OWNER";
        foc::AiType healthy; healthy.type_id = 101; healthy.name = "CONTROL"; healthy.lua_script = "HealthyObjectRoot";
        config.content.types = {missing, unused, healthy};
        tactical::AbilityProfile ability;
        ability.kind = tactical::AbilityKind::invulnerability;
        ability.expiration_frames = 1; ability.recharge_frames = 1;
        tactical::AbilityTable abilities;
        abilities.profiles = {{101, {ability}, false}};
        const std::map<std::string, std::string> modules{
            {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={} FriendlyContrastTypes={} end"},
            {"Data/Scripts/GameObject/HealthyObjectRoot.lua",
                "function Base_Definitions() ServiceRate=0 end\n"
                "function main() while true do Object.Activate_Ability('INVULNERABILITY',true); coroutine.yield(true) end end"}};
        const auto make_world = [&] { return tactical::TacticalSession::create(initial, {}, {}, {}, std::nullopt, {}, {}, abilities); };
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto prepared = foc::prepare_session(config, modules);
            expect(prepared && prepared.value().load_notes.size() == 1
                && prepared.value().load_notes.front().severity == eawr::core::Severity::warning,
                "SOS-46: preparation exposes one warning for a shared absent root");
            auto world = make_world();
            expect(world.has_value(), "SOS-46: both objects exist in the synthetic world");
            if (!prepared || !world) return;
            auto session = auth::ScriptedTacticalSession::create(std::move(world).value(), std::move(prepared.value().scripts));
            if (!session) { expect(false, "SOS-46: scripted session creates"); return; }
            expect(prepared.value().bind(session.value()).has_value(), "SOS-46: missing root does not refuse the session bind");
            if (workers != 1) session.value().scramble_storage_for_testing();
            std::vector<std::string> hashes;
            std::size_t root_notes = 0, control_turns = 0;
            for (unsigned frame = 0; frame < 5; ++frame) {
                auto tick = session.value().step(executor);
                expect(tick.has_value(), "SOS-46: world keeps advancing after missing attachment");
                if (!tick) return;
                for (const auto& diagnostic : tick.value().scripts.diagnostics) {
                    expect(diagnostic.code == auth::codes::script_warning, "SOS-46: absent root raises no runtime error");
                    if (diagnostic.message.find("missing object Lua root") != std::string::npos) ++root_notes;
                }
                control_turns += tick.value().world.object_turn.size();
                const auto units = session.value().world().units();
                expect(units.size() == 2 && std::any_of(units.begin(), units.end(), [](const auto& unit) {
                    return unit.entity_id == 10 && unit.type_id == 100;
                }), "SOS-46: object with missing Lua remains present on every tick");
                hashes.push_back(tick.value().state_sha256);
            }
            expect(root_notes == 1 && control_turns > 0, "SOS-46: warn once, no attachment retries, healthy control still runs");
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "SOS-46: missing-root session is deterministic on 1/2/4/8 workers and shuffled storage");
        }
        auto changed = config;
        changed.content.types[1].lua_script = "DifferentUnplacedRoot";
        auto first = foc::create_session(std::move(make_world()).value(), config, modules);
        auto second = foc::create_session(std::move(make_world()).value(), changed, modules);
        expect(first && second, "SOS-46: sessions with different omitted unplaced roots create");
        if (first && second) {
            const sim::InlineExecutor executor;
            const auto a = first.value().step(executor);
            const auto b = second.value().step(executor);
            expect(a && b && a.value().world.state_sha256 == b.value().world.state_sha256
                && a.value().state_sha256 != b.value().state_sha256,
                "SOS-46: the frozen omission set enters the session identity even without a placed instance");
            auto saved = first.value().save_scripts();
            auto checkpoint = first.value().world().save_checkpoint_state();
            auto rebuilt_world = make_world();
            auto prepared = foc::prepare_session(changed, modules);
            expect(saved && saved.value().native && checkpoint && rebuilt_world && prepared,
                "SOS-46: an otherwise stateless owner retains its omission identity in the checkpoint");
            if (saved && checkpoint && rebuilt_world && prepared) {
                expect(rebuilt_world.value().load_checkpoint_state(checkpoint.value()).has_value(),
                    "SOS-46: identity refusal fixture restores the same world");
                auto restored = auth::ScriptedTacticalSession::restore(std::move(rebuilt_world).value(),
                    std::move(prepared.value().scripts), saved.value());
                expect(restored.has_value(), "SOS-46: identity refusal fixture restores the Lua checkpoint");
                if (restored) {
                    const auto bound = prepared.value().bind(restored.value());
                    expect(!bound && bound.error().code == auth::codes::load_rejected,
                        "SOS-46: checkpoint binding refuses a different omitted unplaced root");
                }
            }
        }
    }
    // Owner rule 2026-12-08 (SOS-46): an object whose present Lua root cannot load (a syntax error, a precompiled chunk) at
    // the battle's start keeps its other behaviour and loses only the attachment, as retail ignores a failed attach. The
    // session starts, the failure is one reported diagnostic, a healthy control keeps running, and every worker count
    // takes the same path.
    for (const auto& broken : {std::string("this is invalid lua !"), std::string("\x1b" "Lup precompiled")}) {
        tactical::TacticalSetup initial;
        initial.seed = 719;
        initial.players = {{1, 1, 1, tactical::player_flag_commandable}};
        initial.units = {{10, 100, 1}, {20, 101, 1}};
        foc::AiSetup config;
        config.seed = initial.seed;
        config.players = {{1, "FIRST", false, false, ""}};
        foc::AiType faulty; faulty.type_id = 100; faulty.name = "BROKEN_OWNER"; faulty.lua_script = "BrokenObjectRoot";
        foc::AiType healthy; healthy.type_id = 101; healthy.name = "CONTROL"; healthy.lua_script = "HealthyObjectRoot";
        config.content.types = {faulty, healthy};
        tactical::AbilityProfile ability;
        ability.kind = tactical::AbilityKind::invulnerability;
        ability.expiration_frames = 1; ability.recharge_frames = 1;
        tactical::AbilityTable abilities;
        abilities.profiles = {{101, {ability}, false}};
        const std::map<std::string, std::string> modules{
            {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={} FriendlyContrastTypes={} end"},
            {"Data/Scripts/GameObject/BrokenObjectRoot.lua", broken},
            {"Data/Scripts/GameObject/HealthyObjectRoot.lua",
                "function Base_Definitions() ServiceRate=0 end\n"
                "function main() while true do Object.Activate_Ability('INVULNERABILITY',true); coroutine.yield(true) end end"}};
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto prepared = foc::prepare_session(config, modules);
            auto world = tactical::TacticalSession::create(initial, {}, {}, {}, std::nullopt, {}, {}, abilities);
            expect(prepared && world, "strictness: a present broken object root prepares and its world creates");
            if (!prepared || !world) return;
            auto session = auth::ScriptedTacticalSession::create(std::move(world).value(), std::move(prepared.value().scripts));
            if (!session) { expect(false, "strictness: scripted session creates"); return; }
            expect(prepared.value().bind(session.value()).has_value(),
                "strictness: a broken object root does not refuse the session at its start");
            if (workers != 1) session.value().scramble_storage_for_testing();
            std::vector<std::string> hashes;
            std::size_t root_faults = 0, control_turns = 0, warning_rows = 0;
            for (unsigned frame = 0; frame < 5; ++frame) {
                auto tick = session.value().step(executor);
                expect(tick.has_value(), "strictness: the battle keeps advancing without the broken attachment");
                if (!tick) return;
                for (const auto& diagnostic : tick.value().scripts.diagnostics) {
                    if (diagnostic.code == auth::codes::script_warning) ++warning_rows;
                    if (diagnostic.message.find("BrokenObjectRoot") != std::string::npos || diagnostic.message.find("BROKENOBJECTROOT") != std::string::npos) {
                        ++root_faults;
                        expect(diagnostic.code == auth::codes::module_rejected, "strictness: the refused root is reported with its module code");
                        expect(diagnostic.message.rfind("Data/Scripts/GameObject/BROKENOBJECTROOT.lua: ", 0) == 0,
                            "strictness: the object-root report names the module that did not load");
                    }
                }
                control_turns += tick.value().world.object_turn.size();
                const auto units = session.value().world().units();
                expect(units.size() == 2, "strictness: the object with the broken script stays in the battle");
                hashes.push_back(tick.value().state_sha256);
            }
            expect(root_faults == 1 && control_turns > 0, "strictness: one report, no attachment retries, the healthy control still runs");
            expect(warning_rows == 0, "strictness: an object-root fault is a module-rejected row, not an EAWR-SCRIPT-0217 note");
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "strictness: the broken-root path is identical on 1/2/4/8 workers and shuffled storage");
        }
    }
    // FH-17: only a script's own fault is tolerated. A refusal of the host itself while the objects start (here an instance
    // identity already taken, "instance IDs are unique") still refuses the battle with its own code, and the allow-list
    // names exactly the codes a script's content can raise.
    {
        tactical::TacticalSetup initial;
        initial.seed = 719;
        initial.players = {{1, 1, 1, tactical::player_flag_commandable}};
        initial.units = {{10, 100, 1}};
        foc::AiSetup config;
        config.seed = initial.seed;
        config.players = {{1, "FIRST", false, false, ""}};
        foc::AiType owner; owner.type_id = 100; owner.name = "OWNER"; owner.lua_script = "HealthyObjectRoot";
        config.content.types = {owner};
        const std::map<std::string, std::string> modules{
            {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={} FriendlyContrastTypes={} end"},
            {"Data/Scripts/GameObject/HealthyObjectRoot.lua", "function Base_Definitions() ServiceRate=0 end\nfunction main() end"}};
        auto prepared = foc::prepare_session(config, modules);
        auto world = tactical::TacticalSession::create(initial);
        expect(prepared && world, "strictness: the host-refusal fixture prepares");
        if (!prepared || !world) return;
        expect(prepared.value().scripts.create_instance(foc::first_object_instance + 10,
            "Data/Scripts/GameObject/HealthyObjectRoot.lua").has_value(), "strictness: the colliding identity is taken beforehand");
        auto session = auth::ScriptedTacticalSession::create(std::move(world).value(), std::move(prepared.value().scripts));
        if (!session) { expect(false, "strictness: scripted session creates for the host-refusal fixture"); return; }
        const auto bound = prepared.value().bind(session.value());
        expect(!bound && bound.error().code == auth::codes::invalid_request,
            "strictness: a host refusal at object start (identity already taken) still refuses the battle with invalid_request");
        for (const auto code : {auth::codes::module_rejected, auth::codes::script_error, auth::codes::instruction_budget,
                auth::codes::identity_quota, auth::codes::logical_quota})
            expect(foc::tactical_ai_detail::is_script_fault_code(code), "strictness: a script's own fault code is tolerated: " + std::string(code));
        for (const auto code : {auth::codes::session_abort, auth::codes::invalid_request, auth::codes::protected_binding,
                auth::codes::weak_or_finalizer, auth::codes::forbidden_capability, auth::codes::impure_comparator,
                auth::codes::save_refused, auth::codes::load_rejected, auth::codes::command_unroutable, auth::codes::missing_api,
                auth::codes::unsupported_api, auth::codes::script_warning, auth::codes::script_log, std::string_view("EAWR-SCRIPT-9999"),
                std::string_view("")})
            expect(!foc::tactical_ai_detail::is_script_fault_code(code), "strictness: a host refusal or unknown code is never tolerated: " + std::string(code));
    }
    const auto fixed = [](int n) { return sim::math::Fixed::from_integer(n).value(); };
    const std::string falcon = R"LUA(
function Base_Definitions()
    assert(Object == nil)
    definitions = (definitions or 0) + 1
    ServiceRate = 1
    samples = 0
    Register_Event('Sample', function() samples = samples + 1 end)
end
function main()
    assert(Object.Is_Valid())
    while true do
        local human = Object.Get_Owner().Is_Human()
        local threat = FindDeadlyEnemy(Object)
        local low = Object.Get_Shield() < 0.2
        if human then low = Object.Is_Ability_Autofire('INVULNERABILITY') and
            Object.Get_Shield() < 0.05 and Object.Get_Hull() < 0.5 end
        if threat and low and Object.Is_Ability_Ready('INVULNERABILITY') then
            Object.Activate_Ability('INVULNERABILITY', true)
        end
        coroutine.yield(true)
    end
end
)LUA";
    const std::string vader = R"LUA(
function Base_Definitions() assert(Object == nil); ServiceRate = 1 end
function main()
    while true do
        if (not Object.Get_Owner().Is_Human() or Object.Is_Ability_Autofire('REPLENISH_WINGMEN')) and
            Object.Get_Contained_Object_Count() < 2 and Object.Is_Ability_Ready('REPLENISH_WINGMEN') then
            Object.Activate_Ability('REPLENISH_WINGMEN', true)
        end
        coroutine.yield(true)
    end
end
)LUA";
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto host = std::make_shared<foc::detail::Host>();
        auto view = std::make_shared<foc::detail::WorldView>();
        host->view = view;
        foc::AiType ship; ship.type_id = 100; ship.lua_script = "ObjectScript_MillenniumFalcon";
        foc::AiType team; team.type_id = 101; team.lua_script = "ObjectScript_VaderTIESquadron";
        host->setup.content.types = {ship, team};
        for (const auto& type : host->setup.content.types) host->types.emplace(type.type_id, &type);
        host->setup.players = {{1, "REBEL", false, true, {}, false}, {2, "EMPIRE", false, true, {}, false}};
        for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
        foc::detail::ViewUnit object;
        object.id = 10; object.type = 100; object.owner = 1; object.hull = fixed(40); object.max_hull = fixed(100);
        object.shield = Real(1) / Real(10);
        object.abilities = {{tactical::AbilityKind::invulnerability, false, true, true}};
        foc::detail::ViewUnit enemy; enemy.id = 20; enemy.owner = 2;
        foc::detail::ViewUnit container; container.id = 30; container.type = 101; container.owner = 1;
        container.container = true; container.members = {31};
        foc::detail::ViewUnit leader; leader.id = 31; leader.owner = 1;
        leader.abilities = {{tactical::AbilityKind::replenish_wingmen, false, true, true}};
        view->units = {object, enemy, container, leader};
        ai::Engine engine(host, {}, {});
        host->engine = &engine;
        ai::EngineContractAccess::threat(engine, 10, 20, 1);
        const auto make_scripts = [&]() {
            auth::ModuleManifest modules;
            expect(modules.add("Data/Scripts/GameObject/OBJECTSCRIPT_MILLENNIUMFALCON.lua", falcon).has_value(), "SOS: Falcon module");
            expect(modules.add("Data/Scripts/GameObject/OBJECTSCRIPT_VADERTIESQUADRON.lua", vader).has_value(), "SOS: Vader module");
            expect(modules.add("Finished.lua", "function Base_Definitions() ServiceRate=0 end; function main() end").has_value(), "SOS: completion module");
            auth::SessionConfig config; config.tick_duration = {1, 30};
            auto created = auth::ScriptScheduler::create(config, std::move(modules));
            if (!created) throw std::runtime_error(created.error().message);
            auto scripts = std::move(created).value();
            std::vector<eawr::core::Diagnostic> errors;
            foc::tactical_ai_detail::register_globals(scripts, host, errors);
            foc::tactical_ai_detail::register_methods(scripts, host, errors);
            expect(errors.empty(), "SOS: production bindings");
            return scripts;
        };
        auto scripts = make_scripts();
        std::uint32_t active = 0, pumps = 0;
        std::vector<auth::ScriptDiagnostic> diagnostics;
        const auto prepare = [&]() {
            std::uint64_t sequence = 0;
            expect(foc::tactical_ai_detail::service_objects(executor, host, scripts, sequence, diagnostics, active, pumps).has_value(),
                "SOS: partitioned attachment and admission");
        };
        const auto tick = [&]() {
            view->tick = scripts.completed_tick() + 1;
            prepare();
            auth::ServiceOptions options; options.host_paced = [](std::uint64_t) { return true; };
            auto result = scripts.service(executor, options);
            if (!result) throw std::runtime_error(result.error().message);
            expect(result.value().diagnostics.empty() && diagnostics.empty(), "SOS: no script diagnostics");
            return std::move(result).value();
        };
        const auto restore = [&]() {
            auto before = scripts.save(executor);
            if (!before) throw std::runtime_error(before.error().message);
            auto fresh = make_scripts();
            expect(fresh.load(before.value()).has_value(), "SOS-32/43: restore into fresh scheduler");
            auto after = fresh.save();
            expect(after && after.value() == before.value(), "SOS-43: canonical restore bytes and callback identity");
            scripts = std::move(fresh);
        };
        prepare();
        expect(active == 2 && scripts.instances().size() == 2 && pumps == 0, "SOS-40: attach starting ship and real container once");
        restore(); // before definitions or any due service
        auto initialized = tick();
        expect(initialized.commands.empty() && pumps == 0, "SOS-30: definitions/main creation do not pump main");
        expect(scripts.reconcile_objects(scripts.object_scripts()).has_value() && scripts.instances().size() == 2,
            "SOS-40: repeated admission does not attach twice");
        restore();
        auto triggered = tick();
        expect(triggered.commands.size() == 2 && pumps == 2, "SOS-15/19: AI thresholds request Falcon and leader replenishment");
        restore(); // after commands were emitted, before downstream application
        auth::ScriptEvent sample; sample.key = {scripts.completed_tick()+1, auth::first_simulation_producer+2, 10, 0};
        sample.target = foc::first_object_instance + 10; sample.kind = auth::ScriptEvent::Kind::dispatch; sample.name = "Sample";
        expect(scripts.submit_event(sample).has_value(), "SOS-43: retained callback event");
        tick(); restore();
        auto samples = scripts.read_global(sample.target, "samples");
        expect(samples && samples.value() && std::get<Real>(samples.value()->data) == Real(1), "SOS-43: callback runs once across restore");
        auto definitions = scripts.read_global(sample.target, "definitions");
        expect(definitions && definitions.value() && std::get<Real>(definitions.value()->data) == Real(1), "SOS-32: restore never repeats definitions");
        // Exact due equality holds; pause is the absence of a world/script tick.
        auto snapshot = scripts.save();
        expect(snapshot && scripts.save().value() == snapshot.value(), "SOS: paused barriers do not advance state or pump");
        std::uint32_t human_uses = 0;
        for (int frame = 4; frame < 75; ++frame) {
            if (frame == 4) {
                // Human shield 0.1 fails, despite low hull and autofire.
                host->setup.players[0].ai = false;
                host->setup.players[0].human = true;
                view->units[2].members.push_back(32); // stale absent member must not count
            }
            if (frame == 36) view->units[0].shield = Real(1) / Real(100);
            if (frame == 40) view->units[3].abilities.clear();
            auto result = tick();
            if (frame < 36) for (const auto& command : result.commands)
                expect(command.issuer != sample.target, "SOS-15: human threshold is stricter than AI");
            for (const auto& command : result.commands) {
                if (command.issuer == sample.target && frame >= 36) ++human_uses;
                if (frame >= 40) expect(command.issuer != foc::first_object_instance+30,
                    "SOS-19: inherited script without authored readiness does not activate");
            }
            if (frame == 50) restore();
            auto hash = scripts.state_hash(executor);
            expect(hash.has_value(), "SOS-43: attachment state hashes");
            if (workers == 1 && hash) reference.push_back(hash.value());
            else if (hash) expect(hash.value() == reference[static_cast<std::size_t>(frame-4)], "SOS-42: 1/2/4/8 state equality");
        }
        expect(human_uses > 0, "SOS-15: human low shield/hull with autofire fires");
        sample.key.tick = scripts.completed_tick()+5;
        expect(scripts.submit_event(sample).has_value(), "SOS-44: stale future callback queued before destruction");
        // Destruction drops callbacks/events and stale generations cannot restart.
        view->units.erase(view->units.begin()); prepare();
        expect(scripts.instances().size() == 1 && scripts.object_scripts().size() == 1, "SOS-33/44: destruction retires registry and Lua state");
        view->units.insert(view->units.begin(), object); view->units[0].id = 40;
        std::sort(view->units.begin(), view->units.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        tick();
        expect(scripts.instances().size() == 2 && scripts.instances().back() == foc::first_object_instance+40, "SOS-40/44: replacement/spawn uses fresh allocation generation");
        auto completed = scripts.reconcile_objects({{{1, 50}, 1, foc::first_object_instance+50, "Finished.lua"}});
        expect(completed && completed.value().empty(), "SOS: completion instance admitted");
        auth::ServiceOptions paced; paced.host_paced = [](std::uint64_t) { return true; };
        expect(scripts.service(executor, paced).has_value(), "SOS: completion initialized");
        auth::ScriptEvent pump; pump.key = {scripts.completed_tick()+1, auth::first_simulation_producer, 50, 0};
        pump.target = foc::first_object_instance+50; pump.kind = auth::ScriptEvent::Kind::pump;
        expect(scripts.submit_event(pump).has_value() && scripts.service(executor, paced).has_value(), "SOS: completion pumped");
        expect(scripts.instances().empty(), "SOS-31/44: finished main detaches");
        expect(scripts.reconcile_objects({{{1, 50}, 1, pump.target, "Finished.lua"}}).has_value(), "SOS: ended identity retained");
        expect(scripts.instances().empty(), "SOS-44: finished attachment never restarts");
        restore();
        auto replacement = scripts.reconcile_objects({{{1, 50}, 2, pump.target, "Finished.lua"}});
        expect(replacement && scripts.instances().size() == 1, "SOS-44: a new generation receives a fresh attachment");
        expect(scripts.reconcile_objects({}).has_value() && scripts.instances().empty(), "SOS: explicit retirement");
        auto missing = scripts.reconcile_objects({{{1, 51}, 1, pump.target+1, "Absent.lua"}});
        expect(missing && missing.value().size() == 1 && missing.value()[0].code == auth::codes::module_rejected,
            "SOS-40: unsupported module diagnoses once");
        auto retry = scripts.reconcile_objects({{{1, 51}, 1, pump.target+1, "Absent.lua"}});
        expect(retry && retry.value().empty() && scripts.instances().empty(), "SOS: rejected attachment does not retry each tick");
    }
}

// SOS-47 (legacy #9130): an object script that despawns its object at its first service and then ends. The Remake orbital
// dummy (a galactic stand-in of a station structure) is the canary: in a space battle its State_Init calls Object.Despawn(),
// then ScriptExit(), then keeps running until its next yield, where a galactic-only call raises a script error. The original
// removes the object at the Despawn call; nothing later in the script undoes that. Each variant requires a library first,
// as the mod's script does. Variant "yield" reaches its yield cleanly; variant "error" raises the error before it.
void despawn_then_exit_contracts() {
    const std::string library = "function ScriptExit() _ScriptExit() end\n";
    const auto module = [](bool error) {
        return std::string("require(\"ProbeOrbitLib\")\n"
            "function Base_Definitions() ServiceRate=0 end\n"
            "function main()\n"
            "    if Get_Game_Mode() == \"Space\" then\n"
            "        Object.Despawn()\n"
            "        ScriptExit()\n"
            "    end\n")
            + (error ? "    error('after despawn')\n" : "")
            + "    coroutine.yield(true)\n"
            "    after_exit = true\n"
            "end\n";
    };
    for (const bool error : {false, true}) {
        const std::string variant = error ? "error" : "yield";
        tactical::TacticalSetup initial;
        initial.seed = 9130;
        initial.players = {{1, 1, 1, tactical::player_flag_commandable}};
        initial.units = {{10, 100, 1}, {20, 101, 1}};
        foc::AiSetup config;
        config.seed = initial.seed;
        config.players = {{1, "FIRST", false, false, ""}};
        foc::AiType dummy; dummy.type_id = 100; dummy.name = "PROBE_ORBITAL_DUMMY"; dummy.lua_script = "Probe_Orbital_Unit";
        foc::AiType control; control.type_id = 101; control.name = "CONTROL";
        config.content.types = {dummy, control};
        const std::map<std::string, std::string> modules{
            {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={} FriendlyContrastTypes={} end"},
            {"Data/Scripts/Library/ProbeOrbitLib.lua", library},
            {"Data/Scripts/GameObject/Probe_Orbital_Unit.lua", module(error)}};
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto world = tactical::TacticalSession::create(initial);
            expect(world.has_value(), "SOS-47: synthetic world creates");
            if (!world) return;
            auto prepared = foc::prepare_session(config, modules);
            expect(prepared && prepared.value().load_notes.empty(), "SOS-47 " + variant + ": the object root and its library load");
            if (!prepared) return;
            auto session = auth::ScriptedTacticalSession::create(std::move(world).value(), std::move(prepared.value().scripts));
            if (!session) { expect(false, "SOS-47: scripted session creates"); return; }
            expect(prepared.value().bind(session.value()).has_value(), "SOS-47: session binds");
            std::vector<std::string> hashes;
            std::vector<std::string> faults;
            std::optional<std::uint64_t> gone_at;
            for (std::uint64_t frame = 0; frame < 8; ++frame) {
                auto tick = session.value().step(executor);
                expect(tick.has_value(), "SOS-47: step completes");
                if (!tick) { std::cerr << tick.error().message << '\n'; return; }
                for (const auto& row : tick.value().scripts.diagnostics) faults.push_back(row.code + " " + row.message);
                hashes.push_back(tick.value().state_sha256);
                const auto units = session.value().world().units();
                const bool dummy_live = std::any_of(units.begin(), units.end(), [](const auto& unit) { return unit.entity_id == 10; });
                if (!dummy_live && !gone_at) gone_at = frame;
                expect(std::any_of(units.begin(), units.end(), [](const auto& unit) { return unit.entity_id == 20; }),
                    "SOS-47 " + variant + ": the unscripted control stays");
            }
            if (workers == 1) {
                std::cout << "SOS-47," << variant << ",gone_at=" << (gone_at ? std::to_string(*gone_at) : std::string("never"))
                          << ",faults=" << faults.size() << '\n';
                for (const auto& fault : faults) std::cout << "SOS-47," << variant << ",fault," << fault << '\n';
            }
            expect(gone_at.has_value(), "SOS-47 " + variant + ": Despawn in the first service removes the object");
            expect(!error || !faults.empty(), "SOS-47 error: the later script error is still reported");
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "SOS-47 " + variant + ": 1/2/4/8 workers give equal states");
        }
    }
}

} // namespace foc_contract
