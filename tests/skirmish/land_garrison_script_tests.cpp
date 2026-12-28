#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "../support/reverse_partition_executor.hpp"
#include "land_test_support.hpp"

#include <algorithm>
#include <iostream>
#include <map>
#include <string>
#include <vector>

// FH-26 to FH-26c (#3212): the garrison calls of land battle scripts. Can_Garrison and Can_Garrison_Fire are queries (LR8-18,
// LR8-19, LR8-27); Garrison, Leave_Garrison and Eject_Garrison issue the ordinary orders (LR8-19, LR8-24); Get_Garrisoned_Units
// lists the squads inside. The scripts below raise an error for every wrong answer, which the host reports as a thread failure.
namespace {
using namespace eawr;
namespace foc = script::foc;
namespace auth = script::authoritative;
using namespace sim::tactical;
using namespace land_test;

testing::Checker checks;
void expect(bool ok, const std::string& message) { checks.check(ok, message.c_str(), std::cerr); }

constexpr TypeId squad_a = 11, squad_b = 13, squad_enemy = 15, squad_wrong = 17, bunker_type = 21;
constexpr TypeId vehicle_company = 41, vehicle_member = 42;
constexpr sim::EntityId a_id = 1, b_id = 2, host_id = 5;

LandCompanyBinding foot_company(const TypeId company) {
    LandCompanyBinding binding;
    binding.type = company; binding.company.id = "synthetic-company-" + std::to_string(company);
    binding.company.team_max_speed = whole(60); binding.company.max_squad_size = 2;
    binding.company.team_collision_class = units::LandCollisionGroup::infantry;
    binding.effective_team_max_speed = whole(60);
    binding.formation_spacing = Fixed::from_ratio(1, 5).value();
    for (int i = 0; i < 2; ++i) {
        units::LandCompanyMember member;
        member.type = "synthetic-member"; member.kind = units::LandObjectKind::infantry;
        member.create_team = true; member.movement_class = "walker"; member.max_speed = whole(80);
        member.locomotor = "synthetic-walking";
        binding.company.members.push_back(member);
        binding.members.push_back({company + 1, {whole(80), whole(120), whole(150), whole(2), whole(1), false,
            units::LandCollisionGroup::infantry}, 0, {}, {}, {}});
    }
    return binding;
}

LandCompanyBinding vehicle_binding() {
    LandCompanyBinding binding;
    binding.type = vehicle_company; binding.company.id = "synthetic-transport";
    binding.company.max_squad_size = 1;
    binding.company.team_locomotor = "TEAM_LOCOMOTOR";
    units::LandCompanyMember member;
    member.type = "synthetic-transport-member"; member.kind = units::LandObjectKind::infantry;
    member.create_team = true; member.movement_class = "walker"; member.locomotor = "synthetic-walking";
    binding.company.members.push_back(member);
    LandMemberBinding physical;
    physical.type = vehicle_member;
    physical.locomotion = {whole(40), whole(120), whole(150), whole(2), whole(3), false, units::LandCollisionGroup::bike};
    physical.hard_x = whole(1); physical.hard_y = whole(2);
    binding.members.push_back(physical);
    return binding;
}

units::LandGarrisonData entrant(const char* category = "Infantry") {
    units::LandGarrisonData data;
    data.entrant = true; data.categories = {category}; data.value = 1;
    return data;
}
units::LandGarrisonData host(const bool bones) {
    units::LandGarrisonData data;
    data.host = true; data.categories = {"Infantry"};
    data.slots = 2; data.radius = whole(100); data.exit_distance = whole(40);
    if (bones) data.bones.emplace_back();
    return data;
}

// `vehicle` replaces the static bunker with a squad whose one member is the host.
TacticalContent content(const bool vehicle) {
    TacticalContent result;
    result.domain = BattleDomain::land;
    result.land_terrain = make_field(std::vector<std::string>(40, std::string(64, '.'))).terrain;
    result.land.clear_bit = clear;
    result.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    for (const auto type : {squad_a, squad_b, squad_enemy, squad_wrong}) result.land.companies.push_back(foot_company(type));
    if (vehicle) result.land.companies.push_back(vehicle_binding());
    else {
        result.land.static_objects.push_back(bunker_type);
        LandOccupation body; body.object = host_id;
        result.land.occupations.push_back(body);
    }
    result.land.garrisons = {{squad_a, entrant()}, {squad_b, entrant()}, {squad_enemy, entrant()}, {squad_wrong, entrant("Vehicle")}};
    if (vehicle) {
        // The loader gives the company row of a lone vehicle the member's garrison data.
        result.land.garrisons.push_back({vehicle_company, host(false)});
        result.land.garrisons.push_back({vehicle_member, host(false)});
    } else result.land.garrisons.push_back({bunker_type, host(true)});
    return result;
}

TacticalSetup setup(const bool vehicle) {
    TacticalSetup result;
    result.domain = BattleDomain::land;
    result.seed = 3212;
    result.content_identity[0] = 32;
    result.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
    const auto add = [&](const sim::EntityId id, const TypeId type, const PlayerId owner, const std::int64_t x, const std::int64_t y) {
        UnitState unit; unit.entity_id = id; unit.type_id = type; unit.owner = owner; unit.position = {whole(x), whole(y), {}};
        result.units.push_back(unit);
    };
    add(a_id, squad_a, 1, 340, 300);
    add(b_id, squad_b, 1, 340, 420);
    add(3, squad_enemy, 2, 1000, 700);
    add(4, squad_wrong, 1, 340, 700);
    add(host_id, vehicle ? vehicle_company : bunker_type, 1, 500, 300);
    return result;
}

foc::AiSetup ai_setup(const bool vehicle) {
    foc::AiSetup result;
    result.domain = BattleDomain::land;
    result.seed = 3212;
    result.players = {{1, "ALPHA", false, false, ""}, {2, "BETA", false, false, ""}};
    result.freestore_module = "";
    const auto add = [&](const TypeId id, const char* name, const bool script = false) {
        foc::AiType type; type.type_id = id; type.name = name;
        if (script) type.lua_script = "ObjectScript_GarrisonProbe";
        result.content.types.push_back(type);
    };
    add(squad_a, "SQUAD_A"); add(squad_b, "SQUAD_B"); add(squad_enemy, "SQUAD_ENEMY"); add(squad_wrong, "SQUAD_WRONG");
    if (vehicle) { add(vehicle_company, "HOST_SQUAD"); add(vehicle_member, "HOST_BODY", true); }
    else add(bunker_type, "BUNKER", true);
    return result;
}

std::map<std::string, std::string> modules(const bool vehicle) {
    std::string probe = R"lua(
function Base_Definitions() ServiceRate = 0 stage = 0 end
function check(ok, what) if not ok then error("garrison probe: " .. what) end end
function inside() return table.getn(Holder.Get_Garrisoned_Units()) end
function wait_for(count) while inside() ~= count do coroutine.yield(true) end end
function main()
    a = Find_First_Object("SQUAD_A")
    b = Find_First_Object("SQUAD_B")
    enemy = Find_First_Object("SQUAD_ENEMY")
    wrong = Find_First_Object("SQUAD_WRONG")
    Holder = HOLDER_EXPRESSION
    check(Holder.Can_Garrison_Fire() == HOLDER_FIRES, "fire capability is the host's bones")
    check(inside() == 0, "an empty host lists nobody")
    check(a.Can_Garrison(Holder), "an own squad with room to spare may enter")
    check(not enemy.Can_Garrison(Holder), "an enemy squad may not")
    check(not wrong.Can_Garrison(Holder), "a squad of another category may not")
    check(not Holder.Can_Garrison(a), "a host is no entrant")
    enemy.Garrison(Holder)
    wrong.Garrison(Holder)
    a.Garrison(Holder)
    coroutine.yield(true)
    coroutine.yield(true)
    check(inside() == 0, "an approaching squad is not inside yet")
    check(not b.Can_Garrison(Holder), "a pending entrant uses the spare slot")
    wait_for(1)
    stage = 1
    check(Holder.Get_Garrisoned_Units()[1] == a, "the squad itself is listed")
    check(a.Get_Owner().Get_Faction_Name() == "ALPHA", "an occupant stays a valid object")
    check(a.Get_Parent_Object() == Object, "an occupant's parent is its host")
    check(not a.Can_Garrison(Holder), "an occupant may not enter again")
    check(not b.Can_Garrison(Holder), "an exact fit is refused by the query")
    b.Garrison(Holder)
    wait_for(2)
    stage = 2
    check(Holder.Get_Garrisoned_Units()[1] == b and Holder.Get_Garrisoned_Units()[2] == a, "last boarded first")
    a.Leave_Garrison()
    wait_for(1)
    stage = 3
    check(Holder.Get_Garrisoned_Units()[1] == b, "only the named squad left")
    a.Leave_Garrison()
    Holder.Eject_Garrison()
    wait_for(0)
    Holder.Eject_Garrison()
    stage = 4
    while true do coroutine.yield(true) end
end
)lua";
    const auto replace = [&probe](const std::string& name, const std::string& value) {
        probe.replace(probe.find(name), name.size(), value);
    };
    replace("HOLDER_EXPRESSION", vehicle ? "Find_First_Object(\"HOST_SQUAD\")" : "Object");
    replace("HOLDER_FIRES", vehicle ? "false" : "true");
    return {{"Data/Scripts/GameObject/OBJECTSCRIPT_GARRISONPROBE.lua", probe},
        {"data/scripts/library/PGAICommands.lua",
            "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
}

struct Run {
    std::vector<std::string> hashes, world_hashes;
    unsigned enters{}, leaves{}, finished{};
};

bool run(const sim::PartitionExecutor& executor, const bool vehicle, const unsigned restore_at, Run& out) {
    auto world = TacticalSession::create(setup(vehicle), content(vehicle));
    if (!world) { expect(false, "land world: " + world.error().message); return false; }
    auto session = foc::create_session(std::move(world).value(), ai_setup(vehicle), modules(vehicle));
    if (!session) { expect(false, "land script host: " + session.error().message); return false; }
    constexpr unsigned frames = 900;
    for (unsigned frame = 1; frame <= frames; ++frame) {
        auto tick = session.value().step(executor);
        if (!tick) { expect(false, "land script session steps: " + tick.error().message); return false; }
        for (const auto& row : tick.value().scripts.diagnostics) expect(false, "script diagnostic: " + row.message);
        for (const auto& failure : tick.value().scripts.thread_failures) {
            expect(false, "frame " + std::to_string(frame) + ": script thread " + std::to_string(failure) + " failed");
            return false;
        }
        for (const auto& row : tick.value().world.diagnostics) expect(false, "world diagnostic: " + row.message);
        for (const auto& route : tick.value().script_input) {
            // Move_To also tells the AI's plan engine about the new order; this battle has none and drops that note.
            expect(route.submitted || route.command.verb == "foc.ai", route.command.verb + " submitted " + route.dropped.message);
            if (route.command.verb == foc::verb_garrison_enter) ++out.enters;
            if (route.command.verb == foc::verb_garrison_leave) ++out.leaves;
        }
        out.hashes.push_back(tick.value().state_sha256);
        out.world_hashes.push_back(tick.value().world.state_sha256);
        const auto residents = session.value().world().land_garrison_residents();
        if (out.finished == 0 && out.leaves == 2 && residents.empty()) out.finished = frame;
        if (frame != restore_at) continue;
        auto saved = session.value().save_scripts();
        auto checkpoint = session.value().world().save_checkpoint_state();
        auto land_section = session.value().world().save_land_checkpoint_state();
        auto rebuilt_world = TacticalSession::create(setup(vehicle), content(vehicle));
        auto rebuilt_ai = foc::prepare_session(ai_setup(vehicle), modules(vehicle));
        const bool loaded = saved && checkpoint && land_section && rebuilt_world && rebuilt_ai
            && rebuilt_world.value().load_checkpoint_state(checkpoint.value())
            && rebuilt_world.value().load_land_checkpoint_state(land_section.value());
        expect(loaded, "the land world and script host rebuild from a checkpoint");
        if (!loaded) return false;
        auto rebuilt = auth::ScriptedTacticalSession::restore(std::move(rebuilt_world).value(),
            std::move(rebuilt_ai.value().scripts), saved.value());
        const bool bound = rebuilt && rebuilt_ai.value().bind(rebuilt.value());
        expect(bound, "the script host binds to the restored world");
        if (!bound) return false;
        session = std::move(rebuilt);
    }
    const auto& final_world = session.value().world();
    expect(final_world.unit_state(a_id).has_value() && final_world.unit_state(b_id).has_value(), "both squads stand outside again");
    return true;
}

void contracts(const bool vehicle) {
    const std::string name = vehicle ? "vehicle host" : "bunker";
    Run golden;
    const platform::ThreadWorkerAdapter serial(1);
    if (!run(serial, vehicle, 0, golden)) return;
    expect(golden.enters == 2, name + ": only the two admitted squads got an entry order");
    expect(golden.leaves == 2 && golden.finished != 0, name + ": one squad left on its own, the host then released the other");
    const auto same = [&](const Run& other) { return other.hashes == golden.hashes && other.world_hashes == golden.world_hashes; };
    for (const unsigned workers : {2U, 4U, 8U}) {
        Run other;
        const platform::ThreadWorkerAdapter executor(workers);
        expect(run(executor, vehicle, 0, other) && same(other), name + ": same states on " + std::to_string(workers) + " workers");
    }
    Run reversed;
    const test_support::ReverseOrderExecutor reverse(4);
    expect(run(reverse, vehicle, 0, reversed) && same(reversed), name + ": same states in reverse partition order");
    // While the first squad walks, while it is inside, and after the second one boarded.
    for (const unsigned at : {4U, golden.finished / 2, golden.finished - 2}) {
        Run resumed;
        expect(run(serial, vehicle, at, resumed) && same(resumed), name + ": a save at frame " + std::to_string(at) + " continues identically");
    }
}

} // namespace

int main() {
    try {
        contracts(false);
        contracts(true);
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return checks.finish();
}
