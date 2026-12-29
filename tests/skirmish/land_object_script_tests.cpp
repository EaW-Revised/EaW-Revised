// SOS-47: a company member and a neutral structure share the land script host.
// The member captures the point and dies. The point holds its first owner after that
// member leaves, pays once, releases a company, then destroys itself.
#include "eawr/platform/live_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "land_test_support.hpp"
#include "../support/check.hpp"
#include "../support/reverse_partition_executor.hpp"

#include <algorithm>
#include <exception>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {
using namespace eawr;
namespace foc = script::foc;
namespace auth = script::authoritative;
using namespace sim::tactical;
using namespace land_test;

testing::Checker checks;
void expect(bool ok, const std::string& message) { checks.check(ok, message.c_str(), std::cerr); }

constexpr TypeId member_type = 12, reward_company = 21, reward_member = 22, point_type = 30;
constexpr sim::EntityId point = 3;

TacticalContent content() {
    TacticalContent result;
    result.domain = BattleDomain::land;
    result.land_terrain = make_field(std::vector<std::string>(64, std::string(64, '.'))).terrain;
    result.land.clear_bit = clear;
    result.land.contacts = {4096, 1, sim::math::Fixed::from_ratio(1, 3).value(), whole(1)};
    DamageRules rules;
    rules.shield_recharge_frames = 30; rules.damage_types = 2; rules.armor_types = 2;
    rules.armor_mods = {whole(1), sim::math::Fixed::from_ratio(1, 2).value(), whole(2), whole(1)};
    result.durability.damage = rules;
    DurabilityProfile health;
    health.type_id = member_type; health.max_hull = whole(12); health.armor_type = 0; health.allow_diminishing_firepower = false;
    result.durability.profiles.push_back(health);
    CombatProfile gun;
    gun.type_id = member_type; gun.category_bits = 1; gun.max_attack_distance = whole(5); // out of range of the other member
    gun.living_projectile_collision = true;
    gun.collision = CollisionBox{{whole(-2), whole(-2), whole(-2)}, {whole(2), whole(2), whole(4)}};
    result.combat.profiles.push_back(gun);
    result.combat.footprints.push_back({member_type, whole(2), whole(2), whole(2)});
    LandCompanyBinding company;
    company.type = member_type - 1; company.company.id = "synthetic-infantry";
    company.company.team_max_speed = whole(40); company.effective_team_max_speed = whole(40);
    company.company.team_collision_class = units::LandCollisionGroup::infantry;
    company.company.max_squad_size = 1;
    company.formation_spacing = sim::math::Fixed::from_ratio(1, 5).value();
    units::LandCompanyMember member;
    member.type = "synthetic-infantry-member"; member.kind = units::LandObjectKind::infantry;
    member.create_team = true; member.movement_class = "walker"; member.max_speed = whole(40); member.locomotor = "synthetic-walking";
    company.company.members.push_back(member);
    company.members.push_back({member_type, {whole(40), whole(120), whole(150), whole(2), whole(1), false,
        units::LandCollisionGroup::infantry}, 0, {}, {}, {}});
    result.land.companies.push_back(company);
    company.type = reward_company;
    company.company.id = "synthetic-reward";
    company.company.population_value = 2;
    company.company.members.front().type = "synthetic-reward-member";
    company.members.front().type = reward_member;
    result.land.companies.push_back(std::move(company));
    result.land.point_objects = {point_type};
    result.land.starting_garrisons = {{point_type, reward_company, 1}};
    result.land.reinforcement.multiplayer = true;
    health.type_id = point_type;
    result.durability.profiles.push_back(health);
    result.economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}};
    result.economy.pads.neutral = 3;
    result.economy.pads.capture = {{point_type, whole(40), sim::math::Fixed::from_ratio(1, 10).value(), {1, 2, 3}}};
    result.economy.pads.influence = {{reward_member, false, false, false}};
    return result;
}

TacticalSetup setup() {
    TacticalSetup result;
    result.domain = BattleDomain::land;
    result.seed = 9238;
    result.content_identity[0] = 92;
    result.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}, {3, 3, 3, 0}};
    UnitState first; first.entity_id = 1; first.type_id = member_type - 1; first.owner = 1;
    first.position = {whole(100), whole(100), {}};
    UnitState second = first; second.entity_id = 2; second.owner = 2; second.position.x = whole(190);
    UnitState structure; structure.entity_id = point; structure.type_id = point_type; structure.owner = 3;
    structure.position = {whole(100), whole(120), {}};
    result.units = {first, second, structure};
    return result;
}

foc::AiSetup ai_setup(const bool with_script) {
    foc::AiSetup result;
    result.domain = BattleDomain::land;
    result.seed = 9238;
    // No AI player at all: the object script host runs for a land start that has only humans.
    result.players = {{1, "ALPHA", false, false, ""}, {2, "BETA", false, false, ""}, {3, "NEUTRAL", true, false, ""}};
    result.freestore_module = "";
    foc::AiType type;
    type.type_id = member_type; type.name = "SYNTHETIC_MEMBER";
    if (with_script) type.lua_script = "ObjectScript_LandProbe";
    result.content.types.push_back(type);
    foc::AiType facility;
    facility.type_id = point_type; facility.name = "SYNTHETIC_POINT";
    facility.capture_point = true;
    facility.spawns_squadrons = true;
    if (with_script) facility.lua_script = "ObjectScript_RewardProbe";
    result.content.types.push_back(facility);
    return result;
}

std::map<std::string, std::string> modules() {
    return {
        {"Data/Scripts/GameObject/OBJECTSCRIPT_LANDPROBE.lua", R"lua(
function Base_Definitions() ServiceRate = 0 pumps = 0 end
function main()
    while true do
        pumps = pumps + 1
        if Object.Get_Owner().Get_Faction_Name() == "ALPHA" then
            if pumps == 1 then Object.Take_Damage(2) end
            if pumps == 6 then Object.Take_Damage(10001) end
            if pumps > 6 then error("pumped after member death") end
        end
        coroutine.yield(true)
    end
end
)lua"},
        {"Data/Scripts/GameObject/OBJECTSCRIPT_REWARDPROBE.lua", R"lua(
function Base_Definitions() ServiceRate = 0 age = 0 end
function main()
    Object.Take_Damage(1)
    Object.Set_Garrison_Spawn(false)
    while Object.Get_Owner().Get_Faction_Name() ~= "ALPHA" do coroutine.yield(true) end
    Object.Get_Owner().Give_Money(37)
    Object.Disable_Capture(true)
    Object.Set_Garrison_Spawn(true)
    Object.Set_Garrison_Spawn(true)
    while age < 10 do
        age = age + 1
        coroutine.yield(true)
    end
    Object.Take_Damage(10001)
    coroutine.yield(true)
    error("pumped after structure death")
end
)lua"},
        {"data/scripts/library/PGAICommands.lua",
            "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
}

struct Run {
    std::vector<std::string> hashes, world_hashes;
    unsigned submitted{}, accepted_hits{}, member_deaths{}, root_deaths{}, point_deaths{}, captures{}, grants{}, releases{};
    unsigned capture_frame{}, payment_frame{}, destruction_frame{};
    bool hit{}, disabled{}, enabled{};
    std::size_t rewards{};
    std::int64_t credits{}, other_credits{};
    std::vector<std::size_t> live_by_frame; // live members of the first player per frame
    std::vector<std::size_t> other_by_frame; // live members of the second player per frame
};

core::Result<auth::ScriptedTacticalSession> fresh(const bool with_script) {
    auto world = TacticalSession::create(setup(), content());
    if (!world) {
        std::cerr << "land world: " << world.error().code << ": " << world.error().message << '\n';
        return core::Result<auth::ScriptedTacticalSession>::failure(world.error());
    }
    auto wrapped = foc::create_session(std::move(world).value(), ai_setup(with_script), modules());
    if (!wrapped) std::cerr << "land object host: " << wrapped.error().code << ": " << wrapped.error().message << '\n';
    return wrapped;
}

void check_payment(const TacticalSession& world, const auth::ScriptedTick& tick) {
    const auto replay = world.record_last_tick();
    const auto grant = std::find_if(replay.commands.begin(), replay.commands.end(), [](const auto& command) {
        return std::holds_alternative<CreditGrantPayload>(command.payload);
    });
    if (grant == replay.commands.end()) { expect(false, "9238: missing recorded grant"); return; }
    const auto issuer = [&](const PlayerCommand& command) -> std::uint64_t {
        for (const auto& route : tick.script_input)
            if (route.submitted && route.key == command.key) return route.command.issuer;
        return 0;
    };
    const auto source = issuer(*grant);
    expect(source && std::any_of(replay.commands.begin(), replay.commands.end(), [&](const auto& command) {
        return std::holds_alternative<ScriptCaptureDisablePayload>(command.payload)
            && command.units == std::vector<sim::EntityId>{point} && issuer(command) == source;
    }), "9238: the point's script both pays and locks capture");
    expect(!world.controller_policy() && !world.debug_use().count && !grant->debug && grant->origin == CommandOrigin::engine
        && !grant->issuing_seat.value && grant->key.player_id == 1 && grant->units.empty()
        && std::get<CreditGrantPayload>(grant->payload).amount == whole(37),
        "9238: the standalone reward records engine provenance for the captor");
    const auto bytes = write_replay(replay);
    if (!bytes) { expect(false, bytes.error().message); return; }
    const auto decoded = parse_replay(bytes.value());
    expect(decoded && decoded.value().commands == replay.commands, "9238: the capture orders retain their provenance in replay");

    auto campaign = replay.setup;
    campaign.campaign.emplace();
    // SOS-47: the point's grant is admitted in every battle mode; what no mode admits stays refused in each.
    for (const auto& [mode, battle] : {std::pair{std::string("standalone"), replay.setup}, std::pair{std::string("campaign"), campaign}}) {
        expect(validate_command_provenance(*grant, battle).has_value(), "9238: a " + mode + " battle admits the point's reward");
        const auto body = encode_command_body(*grant, battle);
        const auto carried = body ? decode_command_body(body.value(), battle) : core::Result<PlayerCommand>::failure(body.error());
        expect(carried && carried.value() == *grant, "9238: a " + mode + " battle carries the point's reward unchanged");
        auto forged = *grant;
        forged.origin = CommandOrigin::ordinary;
        expect(!validate_command_provenance(forged, battle) && !encode_command_body(forged, battle),
            "9238: a plain grant cannot impersonate the point, " + mode);
        forged = *grant;
        forged.issuing_seat = {1};
        expect(!validate_command_provenance(forged, battle) && !encode_command_body(forged, battle),
            "9238: the point's grant names no seat, " + mode);
        forged = *grant;
        forged.debug = true;
        auto console = battle;
        console.debug_permitted = true;
        expect(!validate_command_provenance(forged, console) && !encode_command_body(forged, console),
            "9238: a debug grant cannot carry the point's provenance, " + mode);
        forged = *grant;
        forged.payload = CreditGrantPayload{whole(battle_cheat_credit_cap + 1)};
        expect(!encode_command_body(forged, battle), "9238: the cap applies even to the point's grant, " + mode);
    }
}

bool run(const sim::PartitionExecutor& executor, const unsigned frames, const unsigned restore_at, const bool with_script, Run& out) {
    auto session = fresh(with_script);
    expect(session.has_value(), "9238: a land world wraps with the object script host and no AI player");
    if (!session) return false;
    for (unsigned frame = 1; frame <= frames; ++frame) {
        auto tick = session.value().step(executor);
        expect(tick.has_value(), "9238: land object script session steps, frame=" + std::to_string(frame));
        if (!tick) return false;
        const auto& result = tick.value();
        expect(result.scripts.diagnostics.empty() && result.scripts.thread_failures.empty()
            && result.refused_input.empty() && result.world.diagnostics.empty(), "9238: no host, thread or world errors");
        for (const auto& route : result.script_input) {
            expect(route.submitted, "9238: " + route.command.verb + " submitted " + route.dropped.message);
            if (route.submitted) ++out.submitted;
        }
        for (const auto& event : result.world.snapshot->events()) {
            expect(event.kind != EventKind::order_rejected, "9238: no command rejected during execution");
            if (event.kind == EventKind::order_accepted && event.order == OrderKind::damage) ++out.accepted_hits;
            if (event.kind == EventKind::order_accepted && event.order == OrderKind::credit_grant) {
                ++out.grants;
                out.payment_frame = frame;
                check_payment(session.value().world(), result);
            }
            if (event.kind == EventKind::reinforcement_unloaded) {
                ++out.releases;
                const auto root = session.value().world().unit_state(event.unit);
                expect(event.player == 1 && root && root->owner == 1 && root->type_id == reward_company && !root->purchase_token,
                    "9238: the captured point releases a company for its new owner without a purchase");
            }
            if (event.kind == EventKind::pad_captured && event.unit == point) {
                ++out.captures;
                out.capture_frame = frame;
            }
            if (event.kind == EventKind::unit_destroyed) {
                if (event.unit == point) { ++out.point_deaths; out.destruction_frame = frame; }
                else if (event.unit == 1) ++out.root_deaths;
                else ++out.member_deaths;
            }
        }
        expect(session.value().world().land_landings().empty(), "9238: a reward has no pending transport");
        if (out.payment_frame)
            expect(session.value().world().unit_state(point).has_value() == (frame < out.payment_frame + 10),
                "9238: the point stays live through the delay and is removed on the lethal frame");
        out.rewards = 0;
        for (const auto& account : session.value().world().ledgers()) {
            if (account.player == 1) out.credits = account.credits.raw();
            if (account.player == 2) out.other_credits = account.credits.raw();
        }
        out.hashes.push_back(tick.value().state_sha256);
        out.world_hashes.push_back(tick.value().world.state_sha256);
        std::size_t mine = 0, other = 0;
        for (const auto& unit : session.value().world().units()) {
            if (unit.entity_id == point) {
                if (!unit.garrison_enabled && unit.owner == 3) out.disabled = true;
                if (out.payment_frame) {
                    expect(unit.owner == 1, "9238: Disable_Capture holds the point after its captor dies");
                    if (unit.garrison_enabled) out.enabled = true;
                }
            }
            if (unit.type_id == reward_member && unit.owner == 1) ++out.rewards;
            if (unit.type_id == member_type && unit.owner == 1) {
                const auto health = session.value().world().durability_state(unit.entity_id);
                if (health && health->hull == whole(10)) out.hit = true;
            }
            if (unit.type_id != member_type) continue;
            (unit.owner == 1 ? mine : other) += 1;
        }
        out.live_by_frame.push_back(mine);
        out.other_by_frame.push_back(other);
        if (frame != restore_at) continue;
        auto saved = session.value().save_scripts();
        auto checkpoint = session.value().world().save_checkpoint_state();
        auto land_section = session.value().world().save_land_checkpoint_state();
        auto rebuilt_world = TacticalSession::create(setup(), content());
        auto rebuilt_ai = foc::prepare_session(ai_setup(with_script), modules());
        expect(saved && checkpoint && land_section && rebuilt_world && rebuilt_ai
                && rebuilt_world.value().load_checkpoint_state(checkpoint.value())
                && rebuilt_world.value().load_land_checkpoint_state(land_section.value()),
            "9238: the land world and object host rebuild from a checkpoint");
        if (!saved || !checkpoint || !land_section || !rebuilt_world || !rebuilt_ai) return false;
        auto rebuilt = auth::ScriptedTacticalSession::restore(std::move(rebuilt_world).value(),
            std::move(rebuilt_ai.value().scripts), saved.value());
        expect(rebuilt && rebuilt_ai.value().bind(rebuilt.value()), "9238: the object host binds to the restored land world");
        if (!rebuilt) return false;
        session = std::move(rebuilt);
    }
    return true;
}

constexpr unsigned frames = 30;

// LC-01, SOS-47: each direct release has one command root and one physical pick target.
void direct_release_replay() {
    auto rules = content();
    auto& reward = rules.land.companies.back();
    reward.company.direct_object = true;
    reward.company.population_value.reset();
    reward.company.members.front().create_team = false;
    rules.land.starting_garrisons.front().count = 5;
    auto health = rules.durability.profiles.front();
    health.type_id = reward_member;
    rules.durability.profiles.insert(rules.durability.profiles.begin() + 1, health);
    auto world = TacticalSession::create(setup(), rules);
    if (!world) { expect(false, world.error().message); return; }
    auto session = foc::create_session(std::move(world).value(), ai_setup(true), modules());
    if (!session) { expect(false, session.error().message); return; }
    const platform::ThreadWorkerAdapter serial(1);
    std::vector<std::string> hashes;
    std::vector<sim::EntityId> unloaded;
    unsigned grants = 0;
    for (unsigned frame = 0; frame < frames; ++frame) {
        const auto tick = session.value().step(serial);
        if (!tick) { expect(false, tick.error().message); return; }
        hashes.push_back(tick.value().world.state_sha256);
        for (const auto& event : tick.value().world.snapshot->events()) {
            if (event.kind == EventKind::reinforcement_unloaded && event.player == 1) unloaded.push_back(event.unit);
            if (event.kind == EventKind::order_accepted && event.order == OrderKind::credit_grant) ++grants;
        }
    }
    const auto& live = session.value().world();
    std::vector<sim::EntityId> roots, bodies;
    for (const auto& unit : live.units()) {
        if (unit.type_id == reward_company && unit.owner == 1) roots.push_back(unit.entity_id);
        if (unit.type_id == reward_member && unit.owner == 1) bodies.push_back(unit.entity_id);
    }
    expect(grants == 1 && roots == unloaded && roots.size() == 5 && bodies.size() == 5,
        "one grant releases five roots in allocation order and five physical members");
    if (roots.size() != 5 || bodies.size() != 5) return;
    const auto& motion = *live.land_movement();
    for (std::size_t i = 0; i < roots.size(); ++i) {
        const auto hp = live.durability_state(bodies[i]);
        expect(bodies[i] == roots[i] + 1 && !live.durability_state(roots[i]) && hp && hp->hull == whole(12)
                && std::any_of(motion.members().begin(), motion.members().end(), [&](const auto& member) {
                    return member.object == bodies[i] && motion.squads()[member.squad].object == roots[i];
                }), "each damageable member redirects to its own command root");
    }
    const std::vector<PlayerCommand> hits{
        {{live.completed_tick(), 1, 100}, {roots.front()}, DamagePayload{whole(2)}},
        {{live.completed_tick(), 1, 101}, {bodies.front()}, DamagePayload{whole(2)}}};
    const auto hit = session.value().step(serial, hits);
    if (!hit) { expect(false, hit.error().message); return; }
    hashes.push_back(hit.value().world.state_sha256);
    const auto events = hit.value().world.snapshot->events();
    const auto damaged = live.durability_state(bodies.front());
    expect(damaged && damaged->hull == whole(10) && std::any_of(events.begin(), events.end(), [&](const auto& event) {
        return event.unit == roots.front() && event.kind == EventKind::order_rejected && event.reason == RejectReason::not_damageable;
    }), "damage applies only to the physical member");

    const auto checkpoint = live.save_checkpoint_state();
    const auto land = live.save_land_checkpoint_state();
    auto restored = TacticalSession::create(setup(), rules);
    if (!checkpoint || !land || !restored || !restored.value().load_checkpoint_state(checkpoint.value())
        || !restored.value().load_land_checkpoint_state(land.value())) {
        expect(false, "direct rewards restore after damage"); return;
    }
    const auto saved = restored.value().durability_state(bodies.front());
    expect(saved && saved->hull == whole(10) && !restored.value().durability_state(roots.front()),
        "restore preserves damage and keeps the command root without a health pool");
    const std::vector<PlayerCommand> lethal{{{live.completed_tick(), 1, 102}, {bodies.front()}, DamagePayload{whole(100)}}};
    if (!restored.value().submit(lethal.front())) { expect(false, "restored member accepts damage"); return; }
    const auto death = session.value().step(serial, lethal);
    const auto resumed = restored.value().step(serial);
    if (!death || !resumed) { expect(false, "both worlds step after restoration"); return; }
    hashes.push_back(death.value().world.state_sha256);
    expect(resumed.value().state_sha256 == hashes.back() && !live.unit_state(bodies.front()) && !live.unit_state(roots.front())
            && live.unit_state(bodies.back()) && live.unit_state(roots.back()),
        "loss of one member removes its own command root identically after restore");
    const auto bytes = write_replay(live.record());
    if (!bytes) { expect(false, bytes.error().message); return; }
    const auto replay = parse_replay(bytes.value());
    if (!replay) { expect(false, replay.error().message); return; }
    const auto played = platform::headless_tick_hashes(replay.value(), rules);
    expect(played && played.value() == hashes, "the recorded script commands reproduce every land world hash");
}

void faulty_attachment() {
    auto scripts = modules();
    scripts.at("Data/Scripts/GameObject/OBJECTSCRIPT_REWARDPROBE.lua") = "function broken(";
    auto world = TacticalSession::create(setup(), content());
    if (!world) { expect(false, world.error().message); return; }
    auto session = foc::create_session(std::move(world).value(), ai_setup(true), scripts);
    expect(session.has_value(), "SOS-46: malformed object root leaves the battle playable");
    if (!session) return;
    const platform::ThreadWorkerAdapter serial(1);
    std::size_t diagnostics = 0;
    for (unsigned frame = 0; frame < frames; ++frame) {
        auto tick = session.value().step(serial);
        if (!tick) { expect(false, tick.error().message); return; }
        diagnostics += tick.value().scripts.diagnostics.size();
    }
    expect(diagnostics == 1 && session.value().world().unit_state(point) && !session.value().world().unit_state(1),
        "SOS-46: one diagnostic, a surviving point and an independent working member script");
}

// WLEN-13: Force_Weather() of a script puts the land weather on its next pattern through a recorded order.
void force_weather() {
    auto scripts = modules();
    scripts.at("Data/Scripts/GameObject/OBJECTSCRIPT_LANDPROBE.lua") = R"lua(
function Base_Definitions() ServiceRate = 0 pumps = 0 end
function main()
    while true do
        pumps = pumps + 1
        if pumps == 5 and Object.Get_Owner().Get_Faction_Name() == "ALPHA" then Force_Weather() end
        coroutine.yield(true)
    end
end
)lua";
    auto rules = content();
    LandWeatherPattern rain, snow;
    rain.type = LandWeatherType::rain; rain.intensity = whole(1); rain.duration = whole(500); rain.ease_out = {};
    snow = rain; snow.type = LandWeatherType::snow;
    rules.land.environments = {{"Rain", 1, "RAIN"}};
    rules.land.weather = {{"Rain", "", {rain, snow}}};
    auto world = TacticalSession::create(setup(), rules);
    if (!world) { expect(false, world.error().message); return; }
    auto session = foc::create_session(std::move(world).value(), ai_setup(true), scripts);
    if (!session) { expect(false, session.error().message); return; }
    const platform::ThreadWorkerAdapter serial(1);
    std::vector<unsigned> orders, snows;
    for (unsigned frame = 1; frame <= 12; ++frame) {
        auto tick = session.value().step(serial);
        if (!tick) { expect(false, tick.error().message); return; }
        expect(tick.value().scripts.diagnostics.empty() && tick.value().scripts.thread_failures.empty()
            && tick.value().refused_input.empty(), "WLEN-13: Force_Weather is a known call and its order is taken");
        for (const auto& event : tick.value().world.snapshot->events())
            if (event.kind == EventKind::order_accepted && event.order == OrderKind::script_force_weather) orders.push_back(frame);
        const auto weather = session.value().world().land_weather();
        if (weather && weather->type == LandWeatherType::snow) snows.push_back(frame);
    }
    expect(orders.size() == 1 && !snows.empty() && snows.front() == orders.front() && snows.back() == 12,
        "WLEN-13: one accepted order turns the rain into the next pattern in the same frame");
}

void lifecycle() {
    Run golden;
    const platform::ThreadWorkerAdapter serial(1);
    if (!run(serial, frames, 0, true, golden)) return;
    expect(golden.hit && golden.accepted_hits == 4 && golden.member_deaths == 1 && golden.root_deaths == 1,
        "9238: nonlethal damage precedes member death and last-member squad cleanup");
    expect(golden.captures == 1 && golden.grants == 1 && golden.credits == whole(1037).raw()
        && golden.other_credits == whole(1000).raw(), "9238: capture pays only the first owner, exactly once");
    expect(golden.disabled && golden.enabled && golden.rewards == 1 && golden.releases == 1,
        "9238: enabling a disabled spawner twice releases its starting company once");
    expect(golden.point_deaths == 1 && golden.payment_frame == golden.capture_frame + 1
        && golden.destruction_frame == golden.payment_frame + 10, "9238: separate capture, payment and delayed destruction");
    const auto dead = std::find(golden.live_by_frame.begin(), golden.live_by_frame.end(), std::size_t{0});
    expect(!golden.live_by_frame.empty() && golden.live_by_frame.front() == 1,
        "9238: the scripted object is alive on the first frame");
    expect(dead != golden.live_by_frame.end(), "9238: the script's Take_Damage ends its own land object");
    expect(std::all_of(golden.other_by_frame.begin(), golden.other_by_frame.end(), [](const auto count) { return count == 1; }),
        "9238: the other faction's object of the same type keeps running (the script reads its owner's faction)");
    if (dead == golden.live_by_frame.end() || !golden.payment_frame || !golden.destruction_frame) return;
    Run control;
    if (!run(serial, frames, 0, false, control)) return;
    expect(std::all_of(control.live_by_frame.begin(), control.live_by_frame.end(), [](const auto count) { return count == 1; }),
        "9238: without Lua_Script on the type nothing is attached and the object is never touched");

    expect(control.submitted == 0 && control.captures == 1 && control.grants == 0 && !control.rewards
        && !control.point_deaths && control.credits == whole(1000).raw(), "9238: capture alone produces no script rewards");
    for (const unsigned workers : {2U, 4U, 8U}) {
        Run other;
        const platform::ThreadWorkerAdapter executor(workers);
        if (!run(executor, frames, 0, true, other)) return;
        expect(other.hashes == golden.hashes && other.world_hashes == golden.world_hashes && other.live_by_frame == golden.live_by_frame,
            "9238: land object script digests agree on " + std::to_string(workers) + " workers");
    }
    Run reversed;
    const test_support::ReverseOrderExecutor reverse(4);
    if (!run(reverse, frames, 0, true, reversed)) return;
    expect(reversed.hashes == golden.hashes && reversed.world_hashes == golden.world_hashes,
        "9238: land object script digests agree in reverse partition order");

    const platform::ThreadWorkerAdapter two(2);
    const auto first_dead = static_cast<unsigned>(dead - golden.live_by_frame.begin()) + 1U;
    for (const unsigned at : {1U, 3U, golden.capture_frame, golden.payment_frame, first_dead - 1U, first_dead, first_dead + 2U,
            golden.destruction_frame - 1U, golden.destruction_frame}) {
        Run resumed;
        if (!run(two, frames, at, true, resumed)) return;
        expect(resumed.hashes == golden.hashes && resumed.world_hashes == golden.world_hashes
                && resumed.grants == 1 && resumed.releases == 1 && resumed.rewards == 1
                && resumed.credits == golden.credits && resumed.other_credits == golden.other_credits,
            "9238: a land object script checkpoint at frame " + std::to_string(at) + " continues identically");
    }
}

// WLAB-01, WLAB-03, WLAB-77, WLAB-80: the ability calls of a land battle script reach the land kinds, through the squad and
// through its member. An authored ability the battle binds no slot for answers as a cut one. The script raises an error for
// every wrong answer and destroys its own object once all of them were right.
void ability_calls() {
    constexpr TypeId squad = member_type - 1;
    auto rules = content();
    auto health = rules.durability.profiles.front();
    health.type_id = reward_member;
    rules.durability.profiles.insert(rules.durability.profiles.begin() + 1, health);
    auto body = rules.combat.profiles.front();
    body.type_id = reward_member;
    rules.combat.profiles.push_back(body);
    rules.combat.footprints.push_back({reward_member, whole(2), whole(2), whole(2)});
    UnitAbilityProfile held;
    held.type_id = member_type;
    for (const auto kind : {AbilityKind::sprint, AbilityKind::force_lightning, AbilityKind::jet_pack}) {
        AbilityProfile ability;
        ability.kind = kind;
        ability.expiration_frames = kind == AbilityKind::sprint ? 200 : 0;
        ability.recharge_frames = 300;
        ability.effective_radius = whole(-1);
        if (kind == AbilityKind::force_lightning) ability.gui_activated_ability_name = "synthetic-lightning";
        held.abilities.push_back(ability);
    }
    rules.abilities.profiles = {held};
    rules.land.ability_effects = make_land_ability_effects();
    auto& attack = rules.land.attacks[member_type].emplace_back();
    attack.name = "synthetic-lightning"; attack.kind = AbilityKind::force_lightning;
    attack.range.activation_max = whole(1200); attack.filter.applicable_types = {reward_member};
    attack.chance = whole(1); attack.interval = 2; attack.amount = whole(1); attack.radius = whole(100); attack.travel = 4;
    auto start = setup();
    start.units[1].type_id = reward_company;
    auto ai = ai_setup(false);
    ai.content.types.front().lua_script = "ObjectScript_AbilityProbe";
    ai.content.types.front().abilities = {"SPRINT", "FORCE_LIGHTNING", "JET_PACK", "STIM_PACK"};
    for (const auto& [type, name] : {std::pair{squad, "OWN_SQUAD"}, std::pair{reward_company, "ENEMY_SQUAD"},
             std::pair{reward_member, "ENEMY_BODY"}}) {
        foc::AiType row;
        row.type_id = type; row.name = name;
        ai.content.types.push_back(row);
    }
    auto scripts = modules();
    scripts["Data/Scripts/GameObject/OBJECTSCRIPT_ABILITYPROBE.lua"] = R"lua(
function Base_Definitions() ServiceRate = 0 end
function check(ok, what) if not ok then error("ability probe: " .. what) end end
function pause() coroutine.yield(true) coroutine.yield(true) end
function main()
    squad = Find_First_Object("OWN_SQUAD")
    enemy = Find_First_Object("ENEMY_SQUAD")
    check(squad.Has_Ability("SPRINT") and Object.Has_Ability("sprint"), "a squad has what its member has")
    check(squad.Is_Ability_Ready("SPRINT") and not squad.Is_Ability_Active("SPRINT"), "ready at the start")
    check(not squad.Has_Ability("BERSERKER"), "an ability nobody holds")
    check(squad.Has_Ability("STIM_PACK") and not squad.Is_Ability_Ready("STIM_PACK"), "an authored ability without a slot")
    squad.Activate_Ability("SPRINT", true)
    pause()
    check(squad.Is_Ability_Active("SPRINT") and Object.Is_Ability_Active("SPRINT"), "switched on through the squad")
    Object.Cancel_Ability("SPRINT")
    pause()
    check(not squad.Is_Ability_Active("SPRINT"), "cancelled through the member")
    check(squad.Is_Ability_Ready("FORCE_LIGHTNING"), "an attack is ready")
    check(squad.Activate_Ability("FORCE_LIGHTNING", enemy) == true, "an object target issues an order")
    pause()
    check(not squad.Is_Ability_Ready("FORCE_LIGHTNING"), "the attack was used on the squad's nearest member")
    check(squad.Is_Ability_Ready("JET_PACK"), "a jump is ready")
    place = Find_First_Object("SYNTHETIC_POINT")
    check(squad.Activate_Ability("JET_PACK", place) == true, "an ability that takes a point gets the object's position")
    pause()
    check(not squad.Is_Ability_Ready("JET_PACK"), "the jump was used")
    Object.Take_Damage(10001)
    while true do coroutine.yield(true) end
end
)lua";
    std::vector<std::string> golden;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        auto world = TacticalSession::create(start, rules);
        if (!world) { expect(false, "ability world: " + world.error().message); return; }
        auto session = foc::create_session(std::move(world).value(), ai, scripts);
        if (!session) { expect(false, "ability host: " + session.error().message); return; }
        const platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (unsigned frame = 0; frame < frames; ++frame) {
            const auto tick = session.value().step(executor);
            if (!tick) { expect(false, tick.error().message); return; }
            hashes.push_back(tick.value().state_sha256);
            for (const auto& row : tick.value().world.diagnostics) expect(false, "WLAB-80: refused order: " + row.message);
            for (const auto& row : tick.value().scripts.diagnostics)
                expect(row.message.find("STIM_PACK") != std::string::npos, "WLAB-80: script diagnostic: " + row.message);
            expect(tick.value().scripts.thread_failures.empty(), "WLAB-80: the ability probe reads the right answers");
        }
        expect(!session.value().world().unit_state(1), "WLAB-80: the ability probe ran to its end");
        if (golden.empty()) golden = hashes;
        expect(hashes == golden, "WLAB-80: land ability orders agree on " + std::to_string(workers) + " workers");
    }
}

// FH-25 (#11917), WLAB-19: Should_Switch_Weapons for a member and for its squad, before and after SWAP_WEAPONS. Projectile A
// does 10 of a type that is halved by the target's shield armour, B does 6 of a type that is not. After the swap the member
// compares A with B, but the squad object is still on A and only skips B, so it never asks to swap back.
void weapon_switch() {
    constexpr TypeId squad = member_type - 1;
    auto rules = content();
    auto health = rules.durability.profiles.front();
    health.type_id = reward_member; health.max_hull = whole(1000); health.max_shields = whole(10);
    rules.durability.profiles.insert(rules.durability.profiles.begin() + 1, health);
    auto body = rules.combat.profiles.front();
    body.type_id = reward_member;
    rules.combat.profiles.push_back(body);
    rules.combat.footprints.push_back({reward_member, whole(2), whole(2), whole(2)});
    AbilityProfile swap;
    swap.kind = AbilityKind::swap_weapons;
    swap.effective_radius = whole(-1);
    UnitAbilityProfile held;
    held.type_id = member_type;
    held.abilities = {swap};
    rules.abilities.profiles = {held};
    rules.land.ability_effects = make_land_ability_effects();
    rules.land.weapon_swaps = {{member_type, std::nullopt}};
    auto start = setup();
    start.units[1].type_id = reward_company;
    auto ai = ai_setup(false);
    auto& shooter = ai.content.types.front();
    shooter.lua_script = "ObjectScript_SwitchProbe";
    shooter.abilities = {"SWAP_WEAPONS"};
    shooter.switch_projectiles = {{whole(10), {}, "X", true, true}, {whole(6), {}, "Y", true, true}};
    ai.content.armor_multipliers = {{{"X", "SHIELD"}, sim::math::Fixed::from_ratio(1, 2).value()}};
    for (const auto& [type, name] : {std::pair{squad, "OWN_SQUAD"}, std::pair{reward_company, "ENEMY_SQUAD"},
             std::pair{reward_member, "ENEMY_BODY"}}) {
        foc::AiType row;
        row.type_id = type; row.name = name;
        if (type == reward_member) { row.armor_type = "HULL"; row.shield_armor_type = "SHIELD"; }
        ai.content.types.push_back(row);
    }
    auto scripts = modules();
    scripts["Data/Scripts/GameObject/OBJECTSCRIPT_SWITCHPROBE.lua"] = R"lua(
function Base_Definitions() ServiceRate = 0 end
function check(ok, what) if not ok then error("switch probe: " .. what) end end
function pause() coroutine.yield(true) coroutine.yield(true) end
function main()
    local squad = Find_First_Object("OWN_SQUAD")
    local enemy = Find_First_Object("ENEMY_SQUAD")
    local body = Find_First_Object("ENEMY_BODY")
    check(body.Get_Shield() == 1, "the target starts with its shield")
    check(Object.Should_Switch_Weapons(body) == true, "A does 5 and B 6 against the shield")
    check(Object.Should_Switch_Weapons(enemy) == true, "a squad target stands for its first member")
    check(squad.Should_Switch_Weapons(enemy) == true, "the squad asks with its member's type")
    check(body.Should_Switch_Weapons(Object) == false, "a type with fewer than two projectile types")
    squad.Activate_Ability("SWAP_WEAPONS", true)
    pause()
    check(Object.Should_Switch_Weapons(enemy) == false, "on B the member stays")
    check(squad.Should_Switch_Weapons(enemy) == false, "and so does the squad")
    local hits = 0
    while body.Get_Shield() > 0 do
        hits = hits + 1
        check(hits < 20, "the shield never fell")
        body.Take_Damage(5)
        pause()
    end
    check(Object.Should_Switch_Weapons(enemy) == true, "on B the member would do more with A against the hull")
    check(squad.Should_Switch_Weapons(enemy) == false, "a squad does not ask to swap back")
    Object.Cancel_Ability("SWAP_WEAPONS")
    pause()
    check(Object.Should_Switch_Weapons(enemy) == false, "back on A it does the most against the hull")
    check(squad.Should_Switch_Weapons(enemy) == false, "for the squad too")
    Object.Take_Damage(10001)
    while true do coroutine.yield(true) end
end
)lua";
    std::vector<std::string> golden;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        auto world = TacticalSession::create(start, rules);
        if (!world) { expect(false, "switch world: " + world.error().message); return; }
        auto session = foc::create_session(std::move(world).value(), ai, scripts);
        if (!session) { expect(false, "switch host: " + session.error().message); return; }
        const platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (unsigned frame = 0; frame < frames; ++frame) {
            const auto tick = session.value().step(executor);
            if (!tick) { expect(false, tick.error().message); return; }
            hashes.push_back(tick.value().state_sha256);
            for (const auto& row : tick.value().world.diagnostics) expect(false, "FH-25: refused order: " + row.message);
            for (const auto& row : tick.value().scripts.diagnostics) expect(false, "FH-25: script diagnostic: " + row.message);
            expect(tick.value().scripts.thread_failures.empty(), "FH-25: the switch probe reads the right answers");
        }
        expect(!session.value().world().unit_state(1), "FH-25: the switch probe ran to its end");
        if (golden.empty()) golden = hashes;
        expect(hashes == golden, "FH-25: the weapon switch answers agree on " + std::to_string(workers) + " workers");
    }
}
} // namespace

int main() {
    try {
        lifecycle();
        ability_calls();
        weapon_switch();
        direct_release_replay();
        faulty_attachment();
        force_weather();
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << "\n"; return 1; }
    return checks.finish();
}
