// LE-LOADER: build pads that are not capture points (every stock faction pad and structure pad) become inert pad profiles on
// land: the build menu and the WBP-07 proximity radius are theirs, capture is not. Synthetic tables; the stock-map witness
// (pads and menus from data, a build end to end) is in land_start_tests (installed).
#include "eawr/skirmish/ai.hpp"
#include "eawr/sim/tactical/economy.hpp"
#include "eawr/sim/tactical/pads.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/units/unit_tables.hpp"
#include "../support/check.hpp"

#include <algorithm>
#include <iostream>
#include <limits>

namespace {
using namespace eawr;
using namespace sim::tactical;
using sim::math::Fixed;
testing::Checker checks;
void expect(bool ok, const char* message) { checks.check(ok, message, std::cerr); }

Fixed whole(const std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); }

units::UnitType pad(const std::string& id, const bool capture_point, const std::optional<Fixed> radius) {
    units::UnitType type;
    type.id = id;
    type.build_pad = true;
    type.capture_point = capture_point;
    type.capture_radius = radius;
    type.capture_seconds = whole(2);
    type.affiliation = "Rebel";
    return type;
}

const CaptureProfile* find(const PadRules& rules, const std::string& id) { return rules.point(skirmish::type_id(id)); }

void profiles() {
    skirmish::StartInputs inputs;
    skirmish::StartFaction rebel; rebel.name = "Rebel"; rebel.playable = true;
    inputs.factions.push_back(rebel);
    TacticalSetup setup;
    setup.players = {{1, 1, 1, player_flag_commandable}};
    units::UnitTables land;
    land.domain = BattleDomain::land;
    land.units.push_back(pad("Pad_Faction", false, whole(0)));      // a faction pad: authored radius 0
    land.units.push_back(pad("Pad_Structure", false, whole(200)));   // a structure pad: the type default radius
    auto capturing = pad("Pad_Capturing", true, whole(100));
    capturing.capture_seconds = whole(5);
    land.units.push_back(capturing);
    units::UnitType plain; plain.id = "Not_A_Pad";
    land.units.push_back(plain);
    const auto rules = skirmish::capture_rules(setup, inputs, land);
    expect(static_cast<bool>(rules), "land pad rules build");
    if (!rules) return;
    const auto* faction = find(rules.value(), "Pad_Faction");
    const auto* structure = find(rules.value(), "Pad_Structure");
    const auto* capture = find(rules.value(), "Pad_Capturing");
    expect(faction && !faction->captures && faction->radius == Fixed{} && faction->affiliation.empty() && faction->build_pad,
        "LE-LOADER: a land faction pad without CAPTURE_POINT is an inert pad profile with its authored radius 0");
    expect(structure && !structure->captures && structure->radius == whole(200) && structure->affiliation.empty(),
        "LE-LOADER: a land structure pad keeps the type radius for the proximity test and never captures");
    expect(capture && !capture->captures && capture->radius == whole(100) && capture->transition_seconds == whole(5)
            && capture->affiliation.size() == 1,
        "LE-LOADER: a land pad with CAPTURE_POINT keeps its capture inputs but does not capture until the land capture service (LE-CAPTURE)");
    expect(!find(rules.value(), "Not_A_Pad"), "LE-LOADER: a type that is not a pad gets no profile");
    expect(std::is_sorted(rules.value().capture.begin(), rules.value().capture.end(),
               [](const auto& a, const auto& b) { return a.type < b.type; }), "LE-LOADER: the profiles stay ordered by type");
    // LC-92: in space a pad without CAPTURE_POINT is a pad that never captures; one with it captures.
    auto space = land;
    space.domain = BattleDomain::space;
    const auto space_rules = skirmish::capture_rules(setup, inputs, space);
    const auto* space_pad = space_rules ? find(space_rules.value(), "Pad_Structure") : nullptr;
    const auto* space_point = space_rules ? find(space_rules.value(), "Pad_Capturing") : nullptr;
    expect(space_pad && space_pad->build_pad && !space_pad->captures && space_pad->radius == whole(200) && space_pad->affiliation.empty()
            && space_point && space_point->build_pad && space_point->captures && space_point->affiliation.size() == 1
            && !find(space_rules.value(), "Not_A_Pad"),
        "LC-92: a space pad without CAPTURE_POINT is an inert pad profile; one with it captures");
}

void inertness() {
    CaptureProfile inert;
    inert.type = 5; inert.radius = whole(200); inert.transition_seconds = whole(2); inert.captures = false;
    CaptureProfile live = inert;
    live.captures = true; live.affiliation = {1};
    const auto half = Fixed::from_ratio(-1, 2).value();
    expect(capture_time_improves(live, 1, half) && !capture_time_improves(live, 1, half, player_modifier_floor),
        "the player ledger floor prevents a charge for an already maximal reduction");
    PadState state{};
    const std::vector<Player> players{{1, 1, 1, player_flag_commandable}, {2, 2, 1, player_flag_commandable}, {3, 3, 2, 0}};
    const auto none_before = state.under_construction;
    // An owned pad with no one near it: a capturing pad without stickiness returns to the neutral player; an inert pad keeps
    // its owner (the faction pad of a start belongs to its player and stays so).
    const auto kept = service_capture(inert, state, 1, 3, players, {}, PadRules{}, 7, sim::math::Vec3{});
    expect(kept == 1 && state.progress == Fixed{} && state.under_construction == none_before,
        "LE-LOADER: an inert pad keeps its owner and does not move its capture progress");
    PadState other{};
    const auto lost = service_capture(live, other, 1, 3, players, {}, PadRules{}, 7, sim::math::Vec3{});
    expect(lost != 1 || other.target == 3 || other.progress != Fixed{},
        "LE-LOADER: the same pad as a capture point does start to leave its owner (the case the inert flag prevents)");
}

void validation() {
    const std::vector<Player> players{{1, 1, 1, player_flag_commandable}, {2, 2, 2, 0}};
    EconomyRules rules;
    EconomyPlayer one; one.player = 1;
    rules.players = {one};
    CaptureProfile inert;
    inert.type = 5; inert.radius = whole(200); inert.captures = false;
    rules.pads.capture = {inert};
    rules.pads.neutral = 0;
    // Only the neutral-player rule is under test: any other reason a bare fixture is refused would show in the message.
    const auto about_neutral = [](const core::Result<void>& result) {
        return !result && result.error().message.find("neutral") != std::string::npos;
    };
    expect(!about_neutral(validate_economy(rules, players)), "LE-LOADER: inert pads alone need no declared neutral player");
    rules.pads.capture.front().captures = true;
    expect(about_neutral(validate_economy(rules, players)), "a capturing pad still needs a declared neutral player");
    rules.pads.neutral = 2;
    expect(!about_neutral(validate_economy(rules, players)), "a capturing pad with a declared neutral player passes that rule");
}

// LC-46: where the land start and the shared builder both set an EconomyPlayer row (credits, cap, tech, multipliers), the land row wins;
// the shared builder supplies the queues, income and supported research alongside the pad rules.
void merge_rule() {
    EconomyRules land;
    EconomyPlayer own; own.player = 1; own.credits = whole(500); own.population_cap = 6; own.start_tech = 1; own.max_tech = 3;
    own.credit_multiplier = whole(2);
    land.players = {own};
    EconomyRules builder;
    EconomyPlayer theirs; theirs.player = 1; theirs.credits = whole(9999); theirs.population_cap = 40; theirs.start_tech = 2; theirs.max_tech = 5;
    builder.players = {theirs};
    CaptureProfile inert; inert.type = 5; inert.radius = whole(200); inert.captures = false;
    builder.pads.capture = {inert};
    builder.pads.neutral = 9;
    StationMenu menu; menu.station = 5; menu.faction = 1; menu.station_producer = false;
    BuildOption option; option.type = 7; option.kind = BuildKind::structure; option.price = whole(850); option.available = true;
    menu.options = {option};
    builder.menus = {menu};
    builder.pad_sales.push_back(PadSaleProfile{5, whole(1)});
    IncomeProfile income; income.source = 7; income.base_value = whole(45); income.interval_seconds = whole(5);
    builder.income.push_back(income);
    builder.disabled_types = std::vector<TypeId>{77};
    UpgradeProfile tech; tech.type = 78; tech.increments_tech = true;
    UpgradeProfile unavailable; unavailable.type = 77;
    UpgradeProfile first; first.type = 79;
    UpgradeProfile last; last.type = 82;
    UpgradeProfile live_only; live_only.type = 80;
    builder.upgrades = {unavailable, tech, first, live_only, last};
    CommandBonusProfile capture;
    capture.type = last.type; capture.battlefield = true; capture.capture_delta = Fixed::from_ratio(-1, 2).value();
    land.command_bonuses.push_back(capture);
    capture.type = unavailable.type;
    builder.command_bonuses.push_back(capture);
    capture.type = first.type;
    builder.command_bonuses.push_back(capture);
    capture.type = live_only.type; capture.enabled_players = {1};
    builder.command_bonuses.push_back(capture);
    builder.max_queue = 99;
    skirmish::merge_land_pad_rules(land, std::move(builder));
    expect(land.command_bonuses.size() == 2 && land.capture_upgrade(first.type) == &land.command_bonuses.front()
        && land.capture_upgrade(last.type) == &land.command_bonuses.back(),
        "held capture sources merge in lookup order without disabled or live-only profiles");
    expect(land.players.size() == 1 && land.players.front() == own,
        "LC-46: the land EconomyPlayer row wins over the builder's on credits, cap, tech and multipliers");
    expect(land.pads.capture.size() == 1 && land.pads.capture.front().type == 5 && !land.pads.capture.front().captures
            && land.pads.neutral == 9 && land.menus.size() == 1 && land.menus.front().options.size() == 1
            && land.menus.front().options.front().price == whole(850) && land.pad_sales.size() == 1,
        "LC-46: the pad rules, the build menus and the pad sales come from the builder");
    expect(land.income.size() == 1 && land.income.front().source == 7 && land.income.front().base_value == whole(45),
        "LR4-15: authored pad-tree income reaches the land economy");
    expect(!land.disabled_types.contains(77) && !land.upgrade(77) && land.max_queue == 99
        && land.upgrade(78) && land.upgrade(78)->increments_tech,
        "LR4-02/05: queue capacity and supported research survive without importing space roster flags");
}
}

// The land AI type registry (what GameObject.Build and the type queries resolve against) holds the map's pad rows next to the forces'
// rows, in the authored table order whatever order the pad loader produced them in, and leaves the caller's tables alone.
void ai_registry() {
    const auto row = [](const std::string& id, const std::uint64_t order) {
        units::UnitType type; type.id = id; type.table_order = order; return type;
    };
    units::UnitTables forces;
    forces.domain = BattleDomain::land;
    forces.units = {row("Company_Member", 10), row("Late_Member", 40)};
    const auto registry = [&](const std::vector<units::UnitType>& pad_rows) {
        skirmish::LandStartInputs inputs;
        inputs.pad_tables.domain = BattleDomain::land;
        inputs.pad_tables.units = pad_rows;
        const auto setup = skirmish::land_ai_setup(skirmish::LandStart{}, inputs, forces);
        std::vector<TypeId> ids;
        for (const auto& type : setup.content.types) ids.push_back(type.type_id);
        return ids;
    };
    const auto expected = [&](const std::vector<const char*>& names) {
        std::vector<TypeId> ids;
        for (const auto* name : names) ids.push_back(skirmish::type_id(name));
        return ids;
    };
    const std::vector<units::UnitType> forward{row("Pad_Faction", 20), row("Pad_Structure", 30), row("Company_Member", 10)};
    const std::vector<units::UnitType> backward{forward[2], forward[1], forward[0]};
    expect(registry(forward) == expected({"Company_Member", "Pad_Faction", "Pad_Structure", "Late_Member"}),
        "the land AI registry holds the pad rows between the forces' rows by authored table order, each type once");
    expect(registry(backward) == registry(forward), "the pad loader's row order does not reach the land AI registry");
    expect(registry({}) == expected({"Company_Member", "Late_Member"}), "a map without pads leaves the registry as the forces' tables make it");
    // #6591 A: a pad row without a catalog entry carries the loader's last order; it follows every authored row, whatever the arrival order.
    const auto map_only = row("Map_Only_Pad", std::numeric_limits<std::uint64_t>::max());
    expect(registry({map_only, forward[0], forward[1]}) == expected({"Company_Member", "Pad_Faction", "Pad_Structure", "Late_Member", "Map_Only_Pad"})
            && registry({forward[1], forward[0], map_only}) == registry({map_only, forward[0], forward[1]}),
        "a pad row without a catalog entry sorts after every authored row");
    expect(forces.units.size() == 2, "the caller's tables are not changed by the pad merge");
}

// A pad row indexes the projectile and priority tables of the load that decoded it; merged into the company tables it must point at
// its own projectile again (a stale index ran off the table and crashed the stock start).
void merge_types() {
    units::UnitTables base;
    base.domain = BattleDomain::land;
    units::Projectile shared; shared.id = "Shared_Bolt";
    units::Projectile company_only; company_only.id = "Company_Bolt";
    base.projectiles = {company_only, shared};
    units::UnitType company; company.id = "Company_Member";
    base.units.push_back(company);
    units::UnitTables pads;
    pads.domain = BattleDomain::land;
    units::Projectile pad_bolt; pad_bolt.id = "Pad_Bolt";
    pads.projectiles = {pad_bolt, shared};
    units::UnitType turret; turret.id = "Pad_Turret";
    turret.weapon = units::Weapon{};
    turret.weapon->projectile_index = 0;           // Pad_Bolt in the pad tables
    turret.weapon->charged_projectile_index = 1;   // Shared_Bolt in both tables, at different positions
    turret.death_projectile_indices = {1};
    turret.members = {{"Company_Member", 1, {}}, {"Pad_Craft", 2, {}}, {"Missing", 99, {}}, {"Unset", units::no_index, {}}};
    turret.spawner = units::Spawner{};
    turret.spawner->starting = {{"Pad_Craft", 2, 1}};
    turret.spawner->reserves = {{"Company_Member", 1, 1}};
    turret.spawner->campaign_starting[5] = {{"Company_Member", 1, 1}};
    turret.spawner->campaign_reserves[3] = {{"Pad_Craft", 2, 1}};
    units::UnitType again = company;               // already in the base tables: the base row wins
    units::UnitType craft; craft.id = "Pad_Craft";
    craft.members = {{"Pad_Turret", 0, {}}};      // backward reference to an appended row
    pads.units = {turret, again, craft};
    skirmish::merge_land_pad_types(base, pads);
    expect(base.units.size() == 3 && base.units[1].id == "Pad_Turret" && base.units[2].id == "Pad_Craft", "LE-LOADER: missing types are appended and existing types are reused");
    if (base.units.size() != 3) return;
    const auto& merged = base.units[1];
    const auto id_at = [&](const std::uint32_t index) { return index < base.projectiles.size() ? base.projectiles[index].id : std::string("<out of range>"); };
    expect(merged.weapon && id_at(merged.weapon->projectile_index) == "Pad_Bolt",
        "LE-LOADER: a merged pad weapon still points at its own projectile (appended to the target table)");
    expect(merged.weapon && id_at(merged.weapon->charged_projectile_index) == "Shared_Bolt"
            && merged.death_projectile_indices.size() == 1 && id_at(merged.death_projectile_indices.front()) == "Shared_Bolt",
        "LE-LOADER: a projectile the target tables already hold (by id) is reused, not duplicated");
    expect(std::count_if(base.projectiles.begin(), base.projectiles.end(), [](const auto& row) { return row.id == "Shared_Bolt"; }) == 1,
        "LE-LOADER: the shared projectile exists once");
    expect(merged.members.size() == 4 && merged.members[0].craft_index == 0 && merged.members[1].craft_index == 2
            && merged.members[2].craft_index == units::no_index && merged.members[3].craft_index == units::no_index
            && base.units[2].members.front().craft_index == 1,
        "LE-LOADER: member references map to reused and appended rows in either direction; invalid and unset indices stay unset");
    expect(merged.spawner && merged.spawner->starting.front().squadron_index == 2 && merged.spawner->reserves.front().squadron_index == 0
            && merged.spawner->campaign_starting[5].front().squadron_index == 0 && merged.spawner->campaign_reserves[3].front().squadron_index == 2,
        "LE-LOADER: starting, reserve and campaign spawner references map to their target rows");
}

// #6993 (LR4-05/06): a completed structure's menu sells land companies at the company object's own price, time, queue, limits and
// prerequisites through the shared StationMenu/BuildOption path; what the content cannot sell is listed disabled.
void company_menu() {
    units::UnitTables land;
    land.domain = BattleDomain::land;
    units::UnitType factory; factory.id = "Test_Factory";
    factory.production.buildable = {{"Rebel", {"Co_Priced", "Co_Free", "Co_Slow", "Test_Upgrade", "Not_Decoded"}}};
    land.units.push_back(factory);
    units::UnitType upgrade; upgrade.id = "Test_Upgrade"; upgrade.production.upgrade_object = true;
    upgrade.production.build_cost_multiplayer = whole(100); upgrade.production.build_time_seconds = whole(10);
    upgrade.production.production_queue = "Tactical_Upgrades"; upgrade.production.increments_tech = true;
    upgrade.inactive_abilities = {"Weatherproof_Ability Test_Weather"};
    land.units.push_back(upgrade);
    const auto company = [](const std::string& id, const std::optional<Fixed> price, const std::optional<Fixed> seconds) {
        units::LandCompany row; row.id = id; row.members.push_back({}); row.members.front().type = id + "_Member";
        row.population_value = 1;
        row.production.build_cost_multiplayer = price; row.production.build_time_seconds = seconds;
        row.production.production_queue = "Tactical_Units";
        return row;
    };
    auto priced = company("Co_Priced", whole(900), whole(25));
    priced.production.prerequisites = {"Tech_Two"};
    priced.production.current_player = 2;
    land.land_companies = {priced, company("Co_Free", std::nullopt, std::nullopt), company("Co_Slow", whole(50), whole(100000))};
    skirmish::StartInputs inputs;
    skirmish::StartFaction rebel; rebel.name = "Rebel"; rebel.playable = true;
    inputs.factions.push_back(rebel);
    skirmish::SkirmishStart start;
    start.setup.domain = BattleDomain::land;
    const auto rules = skirmish::economy_rules(start, inputs, land, false);
    expect(static_cast<bool>(rules), "a land economy with company menus builds");
    if (!rules) return;
    const auto* menu = rules.value().menu(skirmish::type_id("Test_Factory"), skirmish::faction_id("Rebel"));
    expect(menu && menu->station_producer && menu->options.size() == 5, "the factory has a producer menu with its five entries");
    if (!menu || menu->options.size() != 5) return;
    const auto* sold = menu->find(skirmish::type_id("Co_Priced"));
    expect(sold && sold->kind == BuildKind::unit && sold->queue == BuildQueue::units && sold->price == whole(900)
            && sold->build_frames == 25 * 30 && sold->ai_build_frames == 25 * 30 && sold->population == 1 && sold->available
            && sold->requirements.prerequisites == std::vector<TypeId>{skirmish::type_id("Tech_Two")}
            && sold->requirements.current_player == std::optional<std::uint32_t>(2U),
        "LR4-05/06: a company entry is a unit at its own price, time (30 frames a second), queue, population, limit and prerequisite");
    // The shared queue rule: too few credits is refused with nothing debited, queued or pooled; exactly the price is accepted.
    PlayerEconomy account; account.player = 1; account.credits = whole(899);
    EconomyPlayer buyer; buyer.player = 1;
    expect(sold != nullptr && queue_build(account, buyer, rules.value(), *sold, 7, 0) == RejectReason::insufficient_credits
            && account.credits == whole(899) && account.queues[0].empty() && account.pool.empty(),
        "a company buy with too few credits is refused: no debit, no queue entry, no pool entry");
    account.credits = whole(900);
    expect(sold != nullptr && queue_build(account, buyer, rules.value(), *sold, 7, 0) == RejectReason::none
            && account.credits == Fixed{} && account.queues[0].size() == 1 && account.queues[0].front().type == sold->type
            && account.queues[0].front().frames == 25 * 30 && account.pool.empty(),
        "a company buy with exactly the price is queued for the build time and the credits are debited");
    const auto* free = menu->find(skirmish::type_id("Co_Free"));
    expect(free && free->kind == BuildKind::unit && !free->available && free->price == Fixed{},
        "a company without a price or time is listed and cannot be bought");
    const auto* slow = menu->find(skirmish::type_id("Co_Slow"));
    expect(slow && !slow->available && !slow->disabled_reason.empty(), "a company with an out-of-range build time is listed disabled with a reason");
    const auto* research = menu->find(skirmish::type_id("Test_Upgrade"));
    expect(research && research->kind == BuildKind::upgrade && !research->available && !research->disabled_reason.empty(),
        "a tech increase cannot make a partially unsupported research object purchasable");
    const auto* unknown = menu->find(skirmish::type_id("Not_Decoded"));
    expect(unknown && !unknown->available, "an entry that is neither a type nor a company stays disabled");
    // The same names in a space table keep the old rule: a company row is a land row.
    auto space = land;
    space.domain = BattleDomain::space;
    start.setup.domain = BattleDomain::space;
    const auto space_rules = skirmish::economy_rules(start, inputs, space, false);
    const auto* space_menu = space_rules ? space_rules.value().menu(skirmish::type_id("Test_Factory"), skirmish::faction_id("Rebel")) : nullptr;
    const auto* space_company = space_menu ? space_menu->find(skirmish::type_id("Co_Priced")) : nullptr;
    expect(space_company && !space_company->available && space_company->kind == BuildKind::upgrade,
        "space tables never read a land company row (the entry stays the unsupported-upgrade listing)");
}

void research_menu() {
    units::UnitTables land;
    land.domain = BattleDomain::land;
    units::UnitType producer; producer.id = "Lab";
    producer.production.buildable = {{"Rebel", {}}};
    auto add = [&](units::UnitType row, const std::string& id) {
        row.id = id;
        producer.production.buildable.front().types.push_back(id);
        land.units.push_back(std::move(row));
    };
    units::UnitType tech;
    tech.production.upgrade_object = true;
    tech.production.build_cost_multiplayer = whole(120);
    tech.production.build_time_seconds = whole(3);
    tech.production.production_queue = "Tactical_Units";
    tech.production.current_allies = 1;
    tech.production.increments_tech = true;
    add(tech, "Tier");
    auto effect = tech;
    effect.production.increments_tech = false;
    effect.production.production_queue = "Tactical_Upgrades";
    effect.production.prerequisites = {"Tier", "Missing"};
    add(effect, "No_Effect");
    units::CombatBonus bonus;
    bonus.types = {"Soldier"};
    bonus.categories = {"Vehicle"};
    bonus.stacking_category = 23;
    bonus.percentages[4] = Fixed::from_ratio(1, 4).value();
    effect.production.combat_bonuses.push_back(bonus);
    effect.inactive_abilities = {"Combat_Bonus_Ability Armor"};
    SpecialAbilityProfile handler;
    handler.kind = SpecialAbilityKind::combat_bonus;
    handler.style = SpecialActivationStyle::ground_automatic;
    effect.special_abilities.push_back(handler);
    add(effect, "Armor");
    auto mixed = effect;
    mixed.production.combat_bonuses.front().percentages[5] = bonus.percentages[4];
    mixed.production.combat_bonuses.front().percentages[6] = bonus.percentages[4];
    add(mixed, "Mixed");
    auto mobile = effect;
    auto& movement = mobile.production.combat_bonuses.front();
    movement.percentages = {};
    movement.percentages[5] = Fixed::from_ratio(-1, 8).value();
    movement.percentages[1] = bonus.percentages[4];
    add(mobile, "Mobile");
    units::BattlefieldBonus capture;
    capture.enabled = true; capture.capture_delta = Fixed::from_ratio(-1, 2).value();
    auto divided = mobile;
    divided.production.battlefield_bonuses.push_back(capture);
    add(divided, "Capture_Mobility");
    divided = tech;
    divided.production.production_queue = "Tactical_Upgrades";
    divided.production.battlefield_bonuses.push_back(capture);
    divided.inactive_abilities = {"Battlefield_Modifier_Ability Quick"};
    add(divided, "Capture_Tech");
    divided.production.increments_tech = false;
    divided.production.income_bonuses.emplace_back();
    add(divided, "Capture_Income");
    auto wrong = effect;
    wrong.special_abilities.front().style = SpecialActivationStyle::space_automatic;
    add(wrong, "Wrong_Mode");
    auto orphan = effect;
    orphan.production.combat_bonuses.front().types = {"Absent"};
    orphan.production.combat_bonuses.front().categories.clear();
    add(orphan, "No_Target");
    auto invalid = tech;
    invalid.production.production_queue = "Other";
    add(invalid, "No_Queue");
    invalid = tech;
    invalid.production.build_cost_multiplayer.reset();
    add(invalid, "No_Price");
    invalid = tech;
    invalid.production.level_up = true;
    add(invalid, "Station_Level");
    land.units.push_back(producer);
    units::UnitType soldier; soldier.id = "Soldier";
    land.units.push_back(soldier);
    units::UnitType vehicle; vehicle.id = "Vehicle_A"; vehicle.category_mask = {"VEHICLE"};
    units::UnitTables selected; selected.domain = BattleDomain::land;
    selected.units = {vehicle, soldier};
    skirmish::StartInputs inputs; inputs.tables = &selected;
    skirmish::SkirmishStart start; start.setup.domain = BattleDomain::land;
    const auto built = skirmish::economy_rules(start, inputs, land, false);
    expect(static_cast<bool>(built), "land research builds from the authored tables");
    if (!built) return;
    const auto& rules = built.value();
    const auto* menu = rules.menu(skirmish::type_id("Lab"), skirmish::faction_id("Rebel"));
    expect(menu && menu->station_producer && menu->options.size() == 13, "the menu retains all research rows");
    if (!menu) return;
    const auto* tier = menu->find(skirmish::type_id("Tier"));
    expect(tier && tier->available && tier->kind == BuildKind::upgrade && tier->queue == BuildQueue::units
        && tier->requirements.current_allies == 1U && tier->price == whole(120) && tier->build_frames == 90
        && rules.upgrade(tier->type) && rules.upgrade(tier->type)->increments_tech,
        "a technology project is an upgrade on the units queue with its own limit, price and duration");
    const auto* armor = menu->find(skirmish::type_id("Armor"));
    const auto* profile = rules.upgrade(skirmish::type_id("Armor"));
    std::vector<TypeId> ids{skirmish::type_id("Soldier"), skirmish::type_id("Vehicle_A")};
    std::sort(ids.begin(), ids.end());
    expect(armor && armor->available && armor->queue == BuildQueue::upgrades && profile
        && profile->bonuses.size() == 1 && profile->bonuses.front().stacking_category == 23
        && profile->bonuses.front().percentages == bonus.percentages && profile->bonuses.front().applicable == ids,
        "exact and category matches from starting and offered types bind once in type order");
    const auto* combined = rules.upgrade(skirmish::type_id("Mobile"));
    expect(combined && menu->find(combined->type) && menu->find(combined->type)->available
        && combined->bonuses.size() == 1 && combined->bonuses.front().stacking_category == 23
        && combined->bonuses.front().percentages == movement.percentages && combined->bonuses.front().applicable == ids,
        "the menu preserves signed speed and damage together for final body and weapon checks");
    expect(armor && !production_allowed(*armor, true, [](TypeId id) {
        ProductionCounts held; held.current_allies = id == skirmish::type_id("Tier") ? 1 : 0; return held;
    }), "one held prerequisite does not substitute for another missing one");
    PlayerEconomy account; account.player = 1; account.credits = whole(500);
    EconomyPlayer player; player.player = 1;
    for (const auto* id : {"No_Effect", "Mixed", "Wrong_Mode", "No_Target", "No_Queue", "No_Price", "Station_Level",
            "Capture_Mobility", "Capture_Tech", "Capture_Income"}) {
        const auto* option = menu->find(skirmish::type_id(id));
        expect(option && !option->available && !option->disabled_reason.empty()
            && queue_build(account, player, rules, *option, 7, 0) == RejectReason::cannot_produce,
            "incomplete research stays visible with a reason and refuses direct purchases");
    }
    expect(account.credits == whole(500) && account.queues[0].empty() && account.queues[1].empty(),
        "unsupported effects never take credits or queue capacity");
}

// #6993: the companies a structure's menu offers join the tables with the unresolved rows that name them, and nothing else.
void merge_companies() {
    units::UnitTables base;
    base.domain = BattleDomain::land;
    units::LandCompany held; held.id = "Co_Held"; held.production.build_cost_multiplayer = whole(1);
    base.land_companies.push_back(held);
    units::UnitTables pads;
    pads.domain = BattleDomain::land;
    units::LandCompany again = held; again.production.build_cost_multiplayer = whole(2);
    units::LandCompany offered; offered.id = "Co_Offered"; offered.team_type = "Offered_Team";
    offered.members.push_back({}); offered.members.front().type = "Offered_Member";
    pads.land_companies = {again, offered};
    pads.unresolved = {{"Offered_Member", "Max_Speed", "x", "bad"}, {"Offered_Team", "FormationSpacing", "y", "bad"},
        {"Pad_Elsewhere", "Max_Speed", "z", "bad"}, {"Co_Held", "Max_Speed", "w", "bad"}};
    skirmish::merge_land_pad_types(base, pads);
    expect(base.land_companies.size() == 2 && base.land_companies.front().production.build_cost_multiplayer == std::optional<Fixed>(whole(1))
            && base.land_companies.back().id == "Co_Offered",
        "a company the tables hold is kept as it is; an offered one is appended");
    expect(base.unresolved.size() == 2 && base.unresolved.front().owner == "Offered_Member" && base.unresolved.back().owner == "Offered_Team",
        "the unresolved rows of the appended company's members and team type come with it; other rows and a held company's do not");
    skirmish::merge_land_pad_types(base, pads);
    expect(base.land_companies.size() == 2 && base.unresolved.size() == 2, "merging the same pad load twice adds nothing");
}

int main() {
    company_menu();
    research_menu();
    merge_companies();
    profiles();
    inertness();
    validation();
    merge_rule();
    merge_types();
    ai_registry();
    return checks.finish();
}
