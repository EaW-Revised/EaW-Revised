// The land AI's perception (docs/behaviour/walks/land-ai.md WLAI-04, WLAI-05, WLAI-06, WLAI-46): the goal targets of a land
// battle are the objects whose type has Has_Land_Evaluator and the map's hint zones; a zone reads its threat cells, an
// object's location reads the zone under it, and AIUsesFogOfWarLand decides whether the AI sees through object fog.

#include "../../support/check.hpp"
#include "ai_engine.hpp"
#include "tactical_ai_world.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/tactical/land_session.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/skirmish/land_fog.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "../../skirmish/land_test_support.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace ai = eawr::script::foc::ai;
namespace auth = eawr::script::authoritative;
namespace foc = eawr::script::foc;
namespace tactical = eawr::sim::tactical;
using eawr::sim::math::Fixed;
using ai::Real;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string& message) {
    local_checker.check(condition, message, std::cerr);
}

constexpr tactical::PlayerId rebel = 11;
constexpr tactical::PlayerId empire = 12;
constexpr tactical::TypeId land_company = 61;
constexpr tactical::TypeId land_member = 62;
constexpr tactical::TypeId prop_type = 70; // no Has_Land_Evaluator

Fixed units(const std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); }

// A land cell's zone key: (row << 16) + column.
std::uint32_t key(const std::uint32_t column, const std::uint32_t row) { return (row << 16) + column; }

// The cells of columns [x0, x1] by rows [y0, y1].
std::vector<std::uint32_t> block(const std::uint32_t x0, const std::uint32_t x1, const std::uint32_t y0, const std::uint32_t y1) {
    std::vector<std::uint32_t> cells;
    for (std::uint32_t row = y0; row <= y1; ++row)
        for (std::uint32_t column = x0; column <= x1; ++column) cells.push_back(key(column, row));
    std::sort(cells.begin(), cells.end());
    return cells;
}

// LR10-16: the zone of a position is the first zone in map order that holds the land cell under it (half a pitch
// rounds up); a cell outside the grid or outside every zone has none.
void zone_lookup() {
    std::vector<foc::AiZone> zones(3);
    zones[0].name = "A"; zones[0].cells = {key(1, 1), key(2, 1)};
    zones[1].name = "B"; zones[1].cells = {key(2, 1), key(3, 1)};
    zones[2].name = "Far"; zones[2].cells = {key(50, 50)};
    const auto table = foc::make_land_zones(zones, units(20), 10, 10);
    const auto at = [&](std::int64_t x, std::int64_t y) { return table->zone_at(units(x), units(y)); };
    expect(at(20, 20) == 0U && at(29, 20) == 0U, "LR10-16: a position up to half a pitch past a cell centre is that cell");
    expect(at(30, 20) == 0U && at(40, 20) == 0U, "LR10-16: a cell two zones hold is the first zone's");
    expect(at(50, 20) == 1U && at(60, 20) == 1U, "LR10-16: the second zone keeps the cells it alone holds");
    expect(!at(0, 0) && !at(80, 20), "LR10-16: a cell no zone holds has no zone");
    expect(!at(-11, 20) && !at(200, 20) && !at(20, 500), "LR10-16: a position off the land grid has no zone");
    expect(table->zones.size() == 3 && table->zones[2].cells.size() == 1,
        "WLAI-05: a zone whose cells lie off the grid stays in the list; it holds no lookup cell");
}

// WLAI-04/05: the land AI setup lists the Has_Land_Evaluator types of every bound table and the map's zones with their
// authored centres widened exactly.
void land_setup_inputs() {
    namespace lt = eawr::land_test;
    eawr::skirmish::LandStart land;
    land.content.land_terrain = lt::make_field(std::vector<std::string>(12, std::string(10, '.'))).terrain;
    eawr::skirmish::LandStartInputs inputs;
    eawr::assets::MapAiZone first;
    first.name = "New Zone 3";
    first.position = eawr::assets::Vec3f{30.5F, 0.1F, 4.0F};
    first.cells = {key(1, 2), key(2, 2)};
    eawr::assets::MapAiZone second;
    second.name = "New Zone 1";
    second.cells = {key(0, 0)};
    inputs.map.ai_zones = {first, second};
    eawr::units::UnitTables forces, pads;
    const auto unit = [](const std::string& id, const bool evaluator) {
        eawr::units::UnitType type;
        type.id = id;
        type.has_land_evaluator = evaluator;
        return type;
    };
    forces.units = {unit("Zeta_Tank", true), unit("Plain_Trooper", false)};
    pads.units = {unit("Alpha_Pad", true)};
    inputs.static_tables.units = {unit("Zeta_Tank", true), unit("Rock", false)};
    eawr::units::LandStaticObject marker, rock;
    marker.id = "Cash_Point_Small"; marker.has_land_evaluator = true;
    rock.id = "Rock_Static";
    inputs.static_tables.land_static_objects = {marker, rock};
    inputs.pad_tables = pads;
    const auto setup = eawr::skirmish::land_ai_setup(land, inputs, forces);
    std::vector<tactical::TypeId> expected{eawr::skirmish::type_id("Zeta_Tank"), eawr::skirmish::type_id("Alpha_Pad"),
        eawr::skirmish::type_id("Cash_Point_Small")};
    std::sort(expected.begin(), expected.end());
    expect(setup.land_evaluator_types == expected,
        "WLAI-04: the goal-target types are the Has_Land_Evaluator types of the forces, pads and static objects, ascending, once");
    expect(setup.land_zones != nullptr && setup.land_zones->zones.size() == 2, "WLAI-05: the setup carries the map's zones");
    if (!setup.land_zones || setup.land_zones->zones.size() != 2) return;
    const auto& zones = setup.land_zones->zones;
    expect(zones[0].name == "New Zone 3" && zones[1].name == "New Zone 1", "WLAI-05: the zones keep map order");
    expect(zones[0].x == ai::to_single(ai::real(61) / ai::real(2))
            && zones[0].y == Real::from_repr(std::bit_cast<std::uint64_t>(static_cast<double>(0.1F))),
        "WLAI-05: a zone's centre is its authored binary32 value, widened exactly");
    expect(zones[1].x == Real{} && zones[1].y == Real{}, "WLAI-05: a zone without an authored centre stands at the origin");
    expect(setup.land_zones->spacing == units(20) && setup.land_zones->width == 10 && setup.land_zones->height == 12,
        "WLAI-05: the zone lookup is over the terrain's land cells");
    expect(setup.land_zones->zone_at(units(40), units(40)) == 0U && setup.land_zones->zone_at(units(0), units(0)) == 1U,
        "WLAI-05: the setup's lookup finds the zones");
    const auto space = eawr::skirmish::ai_setup(eawr::skirmish::SkirmishStart{}, inputs.common, forces);
    expect(space.land_evaluator_types.empty() && space.land_zones == nullptr, "WLAI-05: a space setup has neither");
}

// The land session of ai_cell_fog_tests: 96 x 96 samples of 20 (1920 a side); a land fog of 128 x 128 cells of 15; a
// threat grid of 32 x 32 cells of 60 over (0, 0) to (1920, 1920).
tactical::FogRules land_fog(const tactical::LandTerrain& terrain) {
    auto rules = eawr::skirmish::land_fog_rules(terrain.width(), terrain.height(), terrain.spacing(), units(15), units(6));
    if (!rules) throw std::runtime_error(rules.error().message);
    return rules.value();
}

tactical::TacticalContent land_content() {
    namespace lt = eawr::land_test;
    tactical::TacticalContent content;
    content.domain = tactical::BattleDomain::land;
    content.land_terrain = lt::make_field(std::vector<std::string>(96, std::string(96, '.'))).terrain;
    content.land.clear_bit = lt::clear;
    content.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), lt::whole(1)};
    tactical::LandCompanyBinding binding;
    binding.type = land_company; binding.company.id = "synthetic-company";
    binding.company.team_max_speed = lt::whole(60); binding.company.max_squad_size = 1;
    binding.company.team_collision_class = eawr::units::LandCollisionGroup::infantry;
    binding.effective_team_max_speed = lt::whole(60);
    binding.formation_spacing = Fixed::from_ratio(1, 5).value();
    eawr::units::LandCompanyMember member;
    member.type = "synthetic-member"; member.kind = eawr::units::LandObjectKind::infantry;
    member.create_team = true; member.movement_class = "walker"; member.max_speed = lt::whole(80);
    member.locomotor = "synthetic-walking";
    binding.company.members.push_back(member);
    binding.members.push_back({land_member, {lt::whole(80), lt::whole(120), lt::whole(150), lt::whole(2), lt::whole(1), false,
        eawr::units::LandCollisionGroup::infantry}, 0, {}, {}, {}});
    content.land.companies.push_back(std::move(binding));
    content.fog = land_fog(*content.land_terrain);
    content.sensors = {tactical::SensorProfile{land_company, units(100)}};
    return content;
}

tactical::TacticalSetup land_setup() {
    tactical::TacticalSetup result;
    result.domain = tactical::BattleDomain::land;
    result.seed = 49;
    result.content_identity[0] = 7;
    result.players = {{rebel, 0, 1, tactical::player_flag_commandable}, {empire, 1, 2, tactical::player_flag_commandable}};
    const auto place = [&](eawr::sim::EntityId id, tactical::PlayerId owner, std::int64_t x, std::int64_t y) {
        tactical::UnitState unit;
        unit.entity_id = id; unit.type_id = land_company; unit.owner = owner;
        unit.position = {units(x), units(y), Fixed{}};
        result.units.push_back(unit);
    };
    place(1, rebel, 200, 200);    // reveals the west zone for the rebels
    place(2, empire, 1800, 1800); // the far corner, which the rebels never see
    return result;
}

// The zones over the land cells (index times 20): West holds (100..280, 100..280), East (1400..1580, 100..280), Corner
// (1700..1880, 1700..1880); Middle (800..880, 800..880) holds no object. West's authored centre is its corner (100, 100),
// not the middle of its cells.
std::shared_ptr<const foc::AiLandZones> zones() {
    std::vector<foc::AiZone> list(4);
    list[0].name = "West"; list[0].x = ai::real(100); list[0].y = ai::real(100); list[0].cells = block(5, 14, 5, 14);
    list[1].name = "East"; list[1].x = ai::real(1490); list[1].y = ai::real(190); list[1].cells = block(70, 79, 5, 14);
    list[2].name = "Corner"; list[2].x = ai::real(1790); list[2].y = ai::real(1790); list[2].cells = block(85, 94, 85, 94);
    list[3].name = "Middle"; list[3].x = ai::real(840); list[3].y = ai::real(840); list[3].cells = block(40, 44, 40, 44);
    return foc::make_land_zones(std::move(list), units(20), 96, 96);
}

const std::string equations_xml =
    "<Root>"
    "<Enemy>Variable_Target.EnemyForceUnnormalized</Enemy>"
    "<Friendly>Variable_Target.FriendlyForceUnnormalized</Friendly>"
    "<Concentration>Variable_Target.EnemyUnitConcentrationUnnormalized</Concentration>"
    "<Age>Variable_Target.TimeLastSeenUnnormalized</Age>"
    "<Nearest>Variable_Target.DistanceToNearestEnemy</Nearest>"
    "<LocationEnemy>Variable_Target.Location.EnemyForceUnnormalized</LocationEnemy>"
    "</Root>";

// A land host over the live session; the view is ours (positions set by the test), the fog is the session's.
struct Rig {
    Rig(tactical::TacticalSession& session_ref, const std::size_t workers, const bool uses_fog_land, const bool with_zones = true)
        : session(session_ref), executor(workers) {
        host = std::make_shared<foc::detail::Host>();
        host->world = &session;
        host->setup.domain = tactical::BattleDomain::land;
        host->setup.bounds = foc::AiBounds{ai::real(-480), ai::real(2400), ai::real(2400), ai::real(-480)};
        host->setup.perception.campaign_game = false;
        host->setup.players = {foc::AiPlayer{rebel, "REBEL", false, true, ""}, foc::AiPlayer{empire, "EMPIRE", false, true, ""}};
        for (const foc::AiPlayer& player : host->setup.players) host->players.emplace(player.player, &player);
        foc::AiType company;
        company.type_id = land_company; company.name = "COMPANY"; company.unit_ai = true; company.locomotor = true;
        company.category_bits = 1; company.combat_power = ai::real(100); company.max_attack_distance = ai::real(40);
        foc::AiType prop;
        prop.type_id = prop_type; prop.name = "PROP"; prop.category_bits = 1; prop.combat_power = ai::real(100);
        // A type the space flag marks is no land target.
        prop.space_evaluator = true;
        host->setup.content.types = {company, prop};
        for (const foc::AiType& entry : host->setup.content.types) {
            host->types.emplace(entry.type_id, &entry);
            host->types_by_name.emplace(entry.name, &entry);
        }
        host->setup.land_evaluator_types = {land_company};
        if (with_zones) host->setup.land_zones = zones();
        view = std::make_shared<ai::WorldView>();
        view->players = {foc::detail::ViewPlayer{rebel, 1, 0}, foc::detail::ViewPlayer{empire, 2, 1}};
        add_unit(1, land_company, rebel, 200, 200);
        add_unit(2, land_company, empire, 1800, 1800);
        add_unit(3, prop_type, empire, 840, 840);
        host->view = view;
        host->ai_world = std::make_shared<ai::TacticalWorld>(*host);
        ai::AiData data;
        data.constants.uses_fog_land = uses_fog_land;
        const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
        auto equations = ai::EquationSet::parse({{"land.xml", equations_xml}}, converters);
        expect(equations.has_value(), "the land equations parse");
        if (equations) data.equations = std::move(equations).value();
        engine = std::make_unique<ai::Engine>(host, std::move(data), std::vector<ai::PlanDef>{});
        auto made = auth::ScriptScheduler::create({}, {});
        expect(made.has_value(), "the script scheduler creates");
        if (made) scripts.emplace(std::move(made).value());
    }

    void add_unit(eawr::sim::EntityId id, tactical::TypeId type, tactical::PlayerId owner, std::int64_t x, std::int64_t y) {
        ai::ViewUnit unit;
        unit.id = id; unit.type = type; unit.owner = owner;
        unit.position = {units(x), units(y), Fixed{}};
        unit.visible_to = 3;
        unit.health = ai::real(1);
        view->units.push_back(unit);
        std::sort(view->units.begin(), view->units.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    }
    ai::ViewUnit* row(eawr::sim::EntityId id) {
        for (auto& unit : view->units) if (unit.id == id) return &unit;
        return nullptr;
    }

    void tick() {
        expect(session.step(executor).has_value(), "the land session steps");
        view->tick = session.completed_tick();
        auto before = engine->before_service(*host->ai_world, *scripts, sequence, &executor);
        expect(before.has_value(), "the AI barrier runs");
        auto report = scripts->service(executor);
        expect(report.has_value(), "the script barrier runs");
        if (report) expect(engine->after_service(report.value()).has_value(), "the AI barrier closes");
    }
    void ticks(const int count) { for (int i = 0; i < count; ++i) tick(); }

    std::vector<ai::Target> targets() const {
        ai::PlayerAi player;
        player.player = rebel;
        return host->ai_world->targets(*engine, player);
    }
    std::optional<ai::Target> zone(const std::string& name) const {
        for (const auto& target : targets()) if (target.object == 0 && target.name == name) return target;
        return std::nullopt;
    }
    Real read(const std::string& equation, tactical::PlayerId player, const ai::Target& target) const {
        return engine->evaluate(equation, player, &target).value_or(ai::real(-1));
    }
    Real read_zone(const std::string& equation, tactical::PlayerId player, const std::string& name) const {
        const auto target = zone(name);
        expect(target.has_value(), "the zone target " + name + " exists");
        return target ? read(equation, player, *target) : ai::real(-1);
    }
    Real read_object(const std::string& equation, tactical::PlayerId player, eawr::sim::EntityId object) const {
        ai::Target target;
        target.object = object;
        target.name = "OBJECT_" + std::to_string(object);
        return read(equation, player, target);
    }

    tactical::TacticalSession& session;
    eawr::platform::ThreadWorkerAdapter executor;
    std::shared_ptr<foc::detail::Host> host;
    std::shared_ptr<ai::WorldView> view;
    std::unique_ptr<ai::Engine> engine;
    std::optional<auth::ScriptScheduler> scripts;
    std::uint64_t sequence{};
};

std::unique_ptr<tactical::TacticalSession> start_session() {
    auto made = tactical::TacticalSession::create(land_setup(), land_content());
    expect(made.has_value(), "the land fixture starts");
    if (!made) return nullptr;
    return std::make_unique<tactical::TacticalSession>(std::move(made).value());
}

const std::string identity(64, 'a');

// WLAI-04/05: the land targets, their lifecycle and the zone reads on one live land session. Returns the observations that
// must not depend on the worker count.
std::vector<std::uint64_t> zone_reads(const std::size_t workers) {
    std::vector<std::uint64_t> observed;
    auto session = start_session();
    if (!session) return observed;
    Rig rig(*session, workers, false);
    rig.ticks(30);

    // GS-10 on land: the Has_Land_Evaluator objects in object order, then the zones in map order; no CELL squares.
    const auto list = rig.targets();
    std::vector<std::string> names;
    for (const auto& target : list) names.push_back(target.name);
    expect(names == std::vector<std::string>{"OBJECT_1", "OBJECT_2", "West", "East", "Corner", "Middle"},
        "WLAI-04/05: a land battle's targets are its land-evaluator objects, then its hint zones in map order");
    expect(list.size() == 6 && list[2].cell_x == 0 && list[5].cell_x == 3 && list[2].x == ai::real(100),
        "WLAI-05: a zone target keeps its map index and its authored centre");

    // WLAI-06 / LR10-06: a zone's force is the threat over the threat cells its land cells fall in. The rebel company at
    // (200, 200) is wholly inside West: West holds its whole threat, the zones it is not in hold none.
    const Real whole = rig.engine->grid().force(*rig.host, *rig.view, ai::Rect{Real{}, Real{}, ai::real(1920), ai::real(1920)},
        ~std::uint64_t{0}, empire, false, Real{}, 0);
    const Real west = rig.read_zone("Enemy", empire, "West");
    expect(Real{} < whole && west == whole, "WLAI-06: a zone holding the whole of an object's threat reads all of it");
    expect(rig.read_zone("Enemy", empire, "East") == Real{} && rig.read_zone("Enemy", empire, "Middle") == Real{},
        "WLAI-06: a zone away from the object reads none of it");
    expect(rig.read_zone("Friendly", rebel, "West") == west, "WLAI-06: the friendly read of the owner is the same threat");
    expect(Real{} < rig.read_zone("Concentration", empire, "West") && rig.read_zone("Concentration", empire, "East") == Real{},
        "WLAI-06: a zone's unit concentration counts the objects whose cell is in its footprint");
    // The zone measures from its authored centre (100, 100), 141 from the company, not from the middle of its cells.
    const Real nearest = rig.read_zone("Nearest", empire, "West");
    expect(ai::real(140) < nearest && nearest < ai::real(142), "WLAI-05: a zone's distance is from its authored centre");
    // PE-25: the corner the rebels never saw is as old as the game in every cell; the empire's own corner is younger.
    const Real corner_age = rig.read_zone("Age", rebel, "Corner");
    const Real fps = ai::real(static_cast<std::int64_t>(tactical::logical_frames_per_second));
    const Real game = ai::to_single(ai::real(16 * 30) / ai::to_single(ai::real(16) * fps));
    expect(corner_age == game, "WLAI-06: a zone's age averages its footprint cells (16 never-seen cells, 30 ticks)");
    expect(rig.read_zone("Age", empire, "Corner") < corner_age, "WLAI-06: the age is per player over the same footprint");

    // WLAI-05: an object's location reads the zone under it at the time of the read. A second empire company stands in East;
    // the rebel company in West sees none of it from its location, then all of it once it stands in East.
    rig.add_unit(4, land_company, empire, 1560, 260);
    rig.ticks(30);
    expect(rig.read_object("LocationEnemy", rebel, 1) == Real{}, "WLAI-05: a location in West reads none of East's threat");
    const Real east = rig.read_zone("Enemy", rebel, "East");
    // The grid moves an object's threat on its 300-tick service.
    rig.row(1)->position = {units(1420), units(120), Fixed{}};
    rig.ticks(300);
    expect(Real{} < east && rig.read_object("LocationEnemy", rebel, 1) == rig.read_zone("Enemy", rebel, "East"),
        "WLAI-05: a location that crossed into East reads East's whole threat, beyond the object's own reach");
    expect(rig.read_zone("Enemy", empire, "West") == Real{}, "WLAI-06: the zone it left reads none of it");
    // An object outside every zone reads 0 from its location, though an enemy stands next to it.
    rig.row(1)->position = {units(1200), units(1200), Fixed{}};
    rig.row(4)->position = {units(1210), units(1200), Fixed{}};
    rig.ticks(300);
    expect(Real{} < rig.engine->grid().force(*rig.host, *rig.view, ai::Rect{ai::real(1150), ai::real(1150), ai::real(100),
               ai::real(100)}, ~std::uint64_t{0}, rebel, false, Real{}, 1)
            && rig.read_object("LocationEnemy", rebel, 1) == Real{},
        "WLAI-05: a location in no zone reads no force");

    // WLAI-04: a created object of a land-evaluator type is enrolled (it holds a target or the new-target scan offers it), and
    // a type with only the space flag is neither.
    std::vector<eawr::sim::EntityId> enrolled;
    for (const eawr::sim::EntityId id : std::vector<eawr::sim::EntityId>{1, 2, 3, 4})
        if (rig.engine->target_of_object(id) != nullptr) enrolled.push_back(id);
    for (const auto& target : rig.host->ai_world->new_targets(*rig.engine)) enrolled.push_back(target.object);
    std::sort(enrolled.begin(), enrolled.end());
    expect(enrolled == std::vector<eawr::sim::EntityId>{1, 2, 4},
        "WLAI-04: every land-evaluator object is enrolled, the created one too; the space-flagged prop is not");
    // An owner change keeps the target; it flips which flag it matches. A garrisoned object keeps it; its death ends it.
    ai::Target four;
    four.object = 4; four.name = "OBJECT_4";
    expect(rig.host->ai_world->target_matches(rebel, {"ENEMY_UNIT"}, &four), "WLAI-04: an empire company is a rebel enemy");
    rig.row(4)->owner = rebel;
    expect(rig.host->ai_world->target_alive(four) && rig.host->ai_world->target_matches(rebel, {"FRIENDLY_UNIT"}, &four),
        "WLAI-04: after an owner change the target stays and is matched as the new owner's");
    rig.view->passengers.push_back(*rig.row(4));
    rig.view->passengers.back().garrisoned = true;
    rig.view->units.erase(std::remove_if(rig.view->units.begin(), rig.view->units.end(), [](const auto& unit) { return unit.id == 4; }),
        rig.view->units.end());
    expect(rig.host->ai_world->target_alive(four), "WLAI-04: a garrisoned object keeps its target");
    rig.view->passengers.clear();
    expect(!rig.host->ai_world->target_alive(four), "WLAI-04: a removed object loses its target");
    for (const auto& target : rig.targets())
        expect(target.object != 4, "WLAI-04: a removed object is no target");

    // A land setup without zones has no region targets at all.
    {
        Rig bare(*session, workers, false, false);
        bool regions = false;
        for (const auto& target : bare.targets()) regions = regions || target.object == 0;
        expect(!regions, "WLAI-05: a land map without hint zones has no region target, not the space grid's squares");
    }

    // WLAI-05: the zone footprints are derived again on restore; the restored AI reads the same and saves the same bytes. A
    // continuation saved over other zones is refused.
    auto saved = rig.engine->save_tactical_native(identity, *rig.scripts);
    expect(saved.has_value(), "WLAI-05: the land AI state saves");
    if (saved) {
        Rig again(*session, workers, false);
        again.view->units = rig.view->units;
        again.view->tick = rig.view->tick;
        for (std::uint64_t i = 0; i < rig.scripts->completed_tick(); ++i)
            expect(again.scripts->service(again.executor).has_value(), "the second scheduler advances");
        const auto restored = again.engine->restore_tactical_native(saved.value(), identity, *again.scripts);
        expect(restored.has_value(), "WLAI-05: the land AI state restores");
        if (restored) {
            expect(again.read_zone("Age", rebel, "Corner") == rig.read_zone("Age", rebel, "Corner")
                    && again.read_zone("Enemy", empire, "East") == rig.read_zone("Enemy", empire, "East"),
                "WLAI-05: a restored AI reads its zones as before");
            const auto resaved = again.engine->save_tactical_native(identity, *again.scripts);
            expect(resaved && resaved.value() == saved.value(), "WLAI-05: the restored land state saves the same bytes");
        }
        Rig other(*session, workers, false);
        std::vector<foc::AiZone> moved = zones()->zones;
        moved[1].cells = block(60, 69, 5, 14);
        other.host->setup.land_zones = foc::make_land_zones(std::move(moved), units(20), 96, 96);
        for (std::uint64_t i = 0; i < rig.scripts->completed_tick(); ++i)
            expect(other.scripts->service(other.executor).has_value(), "the third scheduler advances");
        expect(!other.engine->restore_tactical_native(saved.value(), identity, *other.scripts),
            "WLAI-05: a continuation saved over other zones is refused");
    }

    observed.push_back(west.repr);
    observed.push_back(east.repr);
    observed.push_back(corner_age.repr);
    observed.push_back(nearest.repr);
    return observed;
}

// WLAI-46: AIUsesFogOfWarLand decides whether a land AI's object reads see through object fog. Stock False sees through it;
// True hides what the AI player does not see. A human player is fogged either way.
void land_fog_policy() {
    for (const bool uses_fog : {false, true}) {
        auto session = start_session();
        if (!session) return;
        Rig rig(*session, 1, uses_fog);
        rig.row(1)->visible_to = 1; // only the rebels see their company
        rig.ticks(30);
        const std::string label = uses_fog ? "True" : "False";
        const Real west = rig.read_zone("Enemy", empire, "West");
        expect(uses_fog ? west == Real{} : Real{} < west,
            "WLAI-46: with AIUsesFogOfWarLand " + label + " the AI's zone threat " + (uses_fog ? "leaves out" : "counts")
                + " an object it does not see");
        expect(rig.engine->grid().force_visibility(*rig.host, *rig.view, 1, empire) == (uses_fog ? Real{} : ai::real(1)),
            "WLAI-46: the object query follows the land policy (" + label + ")");
        rig.row(1)->visible_to = 3;
        expect(rig.engine->grid().force_visibility(*rig.host, *rig.view, 1, empire) == ai::real(1),
            "WLAI-46: an object the AI sees counts under either policy (" + label + ")");
        rig.row(1)->visible_to = 1;
        rig.host->setup.players[1].ai = false;
        expect(rig.engine->grid().force_visibility(*rig.host, *rig.view, 1, empire) == Real{},
            "WLAI-46: a human player never sees through fog (" + label + ")");
        rig.host->setup.players[1].ai = true;
        // The space policy is a different switch: setting it changes nothing on land.
        auto constants = rig.engine->data().constants;
        expect(constants.uses_fog_land == uses_fog && !constants.uses_fog_space, "WLAI-46: the rig loads only the land policy");
        // The policy is configuration: a continuation saved under one policy is refused under the other.
        auto saved = rig.engine->save_tactical_native(identity, *rig.scripts);
        expect(saved.has_value(), "WLAI-46: the land AI state saves (" + label + ")");
        if (!saved) continue;
        Rig opposite(*session, 1, !uses_fog);
        for (std::uint64_t i = 0; i < rig.scripts->completed_tick(); ++i)
            expect(opposite.scripts->service(opposite.executor).has_value(), "the opposite scheduler advances");
        expect(!opposite.engine->restore_tactical_native(saved.value(), identity, *opposite.scripts),
            "WLAI-46: a continuation refuses the opposite land fog policy (" + label + ")");
        Rig same(*session, 1, uses_fog);
        same.view->units = rig.view->units;
        same.view->tick = rig.view->tick;
        for (std::uint64_t i = 0; i < rig.scripts->completed_tick(); ++i)
            expect(same.scripts->service(same.executor).has_value(), "the same scheduler advances");
        expect(same.engine->restore_tactical_native(saved.value(), identity, *same.scripts).has_value()
                && same.engine->grid().force_visibility(*same.host, *same.view, 1, empire) == (uses_fog ? Real{} : ai::real(1)),
            "WLAI-46: a restored land AI keeps its fog policy (" + label + ")");
    }
}

// WLAI-46: the switch is read from gameconstants.xml beside the space one.
void land_fog_constant() {
    const ai::ConverterFunction converters = [](std::string_view, std::string_view) -> std::optional<Real> { return std::nullopt; };
    const auto load = [&](const std::string& constants) {
        std::map<std::string, std::string, std::less<>> xml;
        for (const std::string& path : ai::ai_xml_files()) xml.emplace(path, "<Root></Root>");
        xml["data/xml/gameconstants.xml"] = constants;
        return ai::load_ai_data(xml, converters);
    };
    for (const auto* flag : {"False", "True", "0", "1", "yes"}) {
        const auto loaded = load(std::string("<Root><AIUsesFogOfWarLand>") + flag + "</AIUsesFogOfWarLand></Root>");
        expect(loaded.has_value(), "WLAI-46: the land fog policy loads");
        if (!loaded) continue;
        const std::string_view text(flag);
        const bool on = text == "True" || text == "1" || text == "yes";
        expect(loaded.value().constants.uses_fog_land == on && !loaded.value().constants.uses_fog_space,
            "WLAI-46: AIUsesFogOfWarLand " + std::string(flag) + " sets the land policy alone");
    }
    const auto absent = load("<Root><AIUsesFogOfWarSpace>True</AIUsesFogOfWarSpace></Root>");
    expect(absent && !absent.value().constants.uses_fog_land, "WLAI-46: without the tag the land policy is off");
}

} // namespace

int main() {
    zone_lookup();
    land_setup_inputs();
    land_fog_constant();
    land_fog_policy();
    std::vector<std::uint64_t> reference;
    for (const std::size_t workers : {1U, 4U}) {
        const auto observed = zone_reads(workers);
        if (reference.empty()) reference = observed;
        expect(!observed.empty() && observed == reference, "WLAI-05/06: the zone reads are equal on 1 and 4 workers");
    }
    std::cout << "AI land perception tests: " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
