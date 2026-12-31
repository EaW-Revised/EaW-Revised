// #944 (WHE-44..46, HCB-44): the battle hero tray's engine-free model. Collection per side from a
// snapshot (standalone and carried heroes, parent health, the automatic highlight, fog, capacity,
// duplicates), the policy fields the retail capture decides (U-12), and that an unchanged snapshot
// produces an equal roster in the same storage. The Godot half (frame art, slots, bars) runs in the
// viewer (tests/presentation/renderer/test_tactical_hud.py).

#include "eawr/presentation/ui/hero_tray.hpp"
#include "eawr/presentation/ui/selection.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "ui_test_support.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <tuple>
#include <vector>

namespace {
using namespace eawr;
namespace ui = presentation::ui;
namespace tactical = sim::tactical;
using test::ui::expect;

constexpr tactical::PlayerId me = 1, ally = 2, enemy = 3, bystander = 4;
constexpr tactical::TypeId gunship = 100, vader = 200, generic = 201, tyber = 202, frigate = 300;

std::vector<tactical::SnapshotPlayer> players() {
    return {{me, 1, false, false}, {ally, 1, false, false}, {enemy, 2, false, false}, {bystander, 9, true, false}};
}

ui::HeroTypeTable types() {
    ui::HeroTypeTable table;
    table.add({vader, true, false, false});
    table.add({tyber, true, false, false});
    table.add({generic, false, true, false, true});
    table.add({frigate, false, false, true});
    table.finish();
    return table;
}

tactical::TacticalInstance instance(const sim::EntityId id, const tactical::TypeId type, const tactical::PlayerId owner,
                                    const double health = 1.0) {
    tactical::TacticalInstance result;
    result.entity_id = id;
    result.type_id = type;
    result.owner = owner;
    tactical::InstanceDurability durability;
    durability.max_hull = sim::math::Fixed::from_raw(sim::math::Fixed::scale * 100);
    durability.hull = sim::math::Fixed::from_raw(static_cast<std::int64_t>(health * 100.0 * sim::math::Fixed::scale));
    result.durability = durability;
    return result;
}

tactical::CarriedObject rider(const sim::EntityId id, const tactical::TypeId type, const sim::EntityId parent) {
    tactical::CarriedObject result;
    result.entity_id = id;
    result.type_id = type;
    result.parent = parent;
    result.named_hero = true;
    return result;
}

struct Fixture {
    std::vector<tactical::SnapshotPlayer> players_{players()};
    ui::HeroTypeTable types_{types()};
    std::vector<tactical::TacticalInstance> instances;
    std::vector<sim::EntityId> visible;
    std::map<sim::EntityId, sim::EntityId> squadron_of;
    ui::HeroTrayPolicy policy;
    ui::HeroRoster roster;
    void collect() {
        ui::collect_heroes({instances, players_, me, visible, &types_, nullptr, &squadron_of}, policy, roster);
    }
};

// The same dispatcher BattleInput calls, with its ordinary selection/order effects.
class ClickEffects final : public ui::CommandSink {
public:
    ClickEffects() {
        const std::array<sim::EntityId, 1> previous{90};
        static_cast<void>(selection.replace(previous));
    }
    core::Result<void> issue(const ui::TacticalIntent& intent) override {
        orders.push_back(intent);
        return core::Result<void>::success();
    }
    void click(Fixture& fixture, const sim::EntityId hero, const bool hostile, const bool right,
               const bool double_click, const ui::HeroEntityResolver& resolve = {}) {
        ui::dispatch_hero_click({fixture.instances, fixture.players_, me, fixture.visible, &fixture.types_, nullptr, &fixture.squadron_of},
            fixture.policy, fixture.roster, hero, hostile, right, double_click, resolve,
            [&](const tactical::TacticalInstance& target, const bool focus, const bool own) {
                const std::array<sim::EntityId, 1> next{target.entity_id};
                if (own) static_cast<void>(selection.replace(next));
                if (focus) ++focuses;
            },
            [&](const tactical::TacticalInstance& target) {
                ui::OrderInput input(*this);
                input.set_selection(selection.units());
                const auto issued = input.world_command({{}, target.entity_id, true}, ui::CommandOrigin::hud_button);
                expect(issued && issued.value(), "an admitted hero target uses ordinary OrderInput");
            });
    }
    void expect_inert(const char* context) const {
        expect(selection.units() == std::vector<sim::EntityId>{90}, context);
        expect(orders.empty(), context);
        expect(focuses == 0, context);
    }
    ui::Selection selection;
    std::vector<ui::TacticalIntent> orders;
    unsigned focuses{};
};

void test_click_dispatch_recollects_a_changed_carrier() {
    Fixture f;
    auto old_carrier = instance(10, frigate, me);
    old_carrier.contained = {rider(11, vader, 10)};
    f.instances = {old_carrier};
    f.collect(); // draw this icon, then change the snapshot without refreshing the tray
    const auto drawn = f.roster.friendly.front();
    old_carrier.contained.clear(); // the old carrier remains alive and selectable
    auto new_carrier = instance(20, frigate, me);
    new_carrier.contained = {rider(11, vader, 20)};
    f.instances = {old_carrier, new_carrier};
    ClickEffects effects;
    effects.click(f, drawn.hero, false, false, false);
    expect(effects.selection.units() == std::vector<sim::EntityId>{20},
        "an old icon selects its current carrier, not the still-live former carrier");
    expect(effects.orders.empty() && effects.focuses == 0, "a single carried-hero click neither orders nor focuses");
}

void test_click_dispatch_rejects_dead_and_changed_owner_carriers() {
    Fixture f;
    auto carrier = instance(10, frigate, me);
    carrier.contained = {rider(11, vader, 10)};
    f.instances = {carrier};
    f.collect();
    f.instances.front().durability->hull = {};
    ClickEffects dead;
    dead.click(f, 11, false, false, true);
    dead.expect_inert("a drawn icon whose live carrier now has zero hull cannot select, order or focus");

    f.instances = {carrier};
    f.collect();
    f.instances.front().owner = enemy;
    ClickEffects changed;
    changed.click(f, 11, false, false, true);
    changed.expect_inert("a formerly friendly carrier now owned by an enemy cannot select, order or focus");

    f.collect(); // draw the now-hostile icon, then change it back before right click
    f.instances.front().owner = me;
    f.visible = {10};
    ClickEffects changed_back;
    changed_back.click(f, 11, true, true, false);
    changed_back.expect_inert("a stale hostile icon cannot attack a carrier now on the friendly side");

    f.instances = {carrier};
    f.collect();
    f.instances.clear();
    ClickEffects removed;
    removed.click(f, 11, false, false, true);
    removed.expect_inert("a removed carrier cannot be acted on through its old icon");
}

void test_click_dispatch_requires_sight_of_both_craft_and_command_container() {
    Fixture f;
    f.instances = {instance(11, vader, enemy), instance(20, gunship, enemy)};
    const ui::HeroEntityResolver squadron = [](sim::EntityId) { return sim::EntityId{20}; };
    for (const auto& visible : {std::vector<sim::EntityId>{11}, std::vector<sim::EntityId>{20}}) {
        f.visible = visible;
        f.collect();
        ClickEffects hidden;
        hidden.click(f, 11, true, true, false, squadron);
        hidden.expect_inert("both the represented craft and its ordered squadron container must be visible");
    }
    f.visible = {11, 20};
    ClickEffects seen;
    seen.click(f, 11, true, true, false, squadron);
    expect(seen.orders.size() == 1 && seen.orders.front().verb == ui::TacticalVerb::attack
        && seen.orders.front().target == 20, "a visible hero craft targets its visible command container");
    expect(seen.selection.units() == std::vector<sim::EntityId>{90} && seen.focuses == 0,
        "the ordinary attack changes neither selection nor camera");
    f.instances.back().owner = me;
    ClickEffects changed_container;
    changed_container.click(f, 11, true, true, false, squadron);
    changed_container.expect_inert("an ordered container on a different side is not an enemy target");
}

void test_click_dispatch_does_not_select_a_teammates_hero() {
    Fixture f;
    f.instances = {instance(2, vader, me), instance(3, tyber, ally)};
    f.collect();
    expect(f.roster.friendly.size() == 2, "the friendly tray still lists the teammate's hero");
    ClickEffects teammate;
    teammate.click(f, 3, false, false, false);
    teammate.expect_inert("a single click on a teammate's hero icon does not select it");
    ClickEffects teammate_double;
    teammate_double.click(f, 3, false, false, true);
    expect(teammate_double.selection.units() == std::vector<sim::EntityId>{90} && teammate_double.orders.empty()
            && teammate_double.focuses == 1,
        "WHE-47: a double click on a teammate's hero icon focuses the camera but does not change the selection");
    ClickEffects own;
    own.click(f, 2, false, false, false);
    expect(own.selection.units() == std::vector<sim::EntityId>{2}, "the local player's own hero icon still selects");
}

void test_standalone_heroes_by_side() {
    Fixture f;
    f.instances = {instance(1, gunship, me), instance(2, vader, me, 0.5), instance(3, tyber, ally), instance(4, vader, enemy),
                   instance(5, tyber, bystander)};
    f.visible = {1, 2, 3, 4, 5};
    f.collect();
    expect(f.roster.friendly.size() == 2, "the local team's heroes (own and allied) fill the friendly tray");
    expect(f.roster.friendly[1].hero == 2 && f.roster.friendly[1].represented == 2, "a standalone hero stands for itself");
    expect(f.roster.friendly[1].type == vader && f.roster.friendly[0].hero == 3,
        "WHE-72: the newest hero (highest object id) is slot 0, next to the screen edge");
    expect(f.roster.friendly[1].health > 0.49F && f.roster.friendly[1].health < 0.51F, "a hero shows its display health");
    expect(f.roster.hostile.size() == 1 && f.roster.hostile[0].hero == 4, "the opposing team's visible hero fills the hostile tray");
    expect(f.roster.hostile[0].owner == enemy, "an entry keeps its owner");
}

void test_neutral_and_non_heroes_have_no_icon() {
    Fixture f;
    f.instances = {instance(1, gunship, me), instance(5, tyber, bystander)};
    f.visible = {1, 5};
    f.collect();
    expect(f.roster.friendly.empty() && f.roster.hostile.empty(), "a ship and a neutral hero have no icon");
}

void test_carried_hero_stands_for_its_carrier() {
    Fixture f;
    auto carrier = instance(10, frigate, me, 0.25);
    carrier.contained = {rider(11, vader, 10)};
    f.instances = {carrier};
    f.visible = {10};
    f.collect();
    expect(f.roster.friendly.size() == 1, "a carried hero gets an icon");
    expect(f.roster.friendly[0].hero == 11 && f.roster.friendly[0].represented == 10,
        "WHE-45: the hero identity and the represented carrier are kept apart");
    expect(f.roster.friendly[0].type == vader, "the portrait is the rider's type");
    expect(f.roster.friendly[0].health > 0.24F && f.roster.friendly[0].health < 0.26F,
        "WHE-45: a carried hero shows its parent's health");
    f.policy.list_carried_heroes = false;
    f.collect();
    expect(f.roster.friendly.empty(), "the carried-hero policy switch removes the icon");
}

void test_current_roster_rebinds_and_removes_heroes() {
    Fixture f;
    auto first = instance(10, frigate, me);
    first.contained = {rider(11, vader, 10)};
    f.instances = {first};
    f.collect();
    const auto drawn = f.roster.friendly.front();
    auto next = instance(20, frigate, me);
    next.contained = {rider(11, vader, 20)};
    f.instances = {next};
    f.collect();
    expect(f.roster.friendly.front().hero == drawn.hero && f.roster.friendly.front().represented == 20,
        "WHE-47: recollecting the hero identity resolves a changed live carrier");
    f.instances.front().owner = enemy;
    f.collect();
    expect(f.roster.friendly.empty() && f.roster.hostile.front().hero == drawn.hero,
        "ownership changes invalidate a stale friendly entry");
    f.instances.clear();
    f.collect();
    expect(f.roster.friendly.empty() && f.roster.hostile.empty(),
        "a dead carrier and its hero cannot resolve from a stale drawn entry");
}

void test_nested_riders_and_contained_bar_gate() {
    Fixture f;
    auto carrier = instance(10, gunship, me);
    auto team = rider(11, gunship, 10);
    team.named_hero = false;
    team.members = {rider(12, tyber, 11)};
    carrier.contained = {team};
    f.instances = {carrier};
    f.visible = {10};
    f.collect();
    expect(f.roster.friendly.size() == 1 && f.roster.friendly[0].hero == 12, "a hero inside a carried team is found");
    f.policy.contained_requires_bars = true;
    f.collect();
    expect(f.roster.friendly.empty(), "U-12 gate: a carrier without contained bars lists no rider");
    f.instances[0].type_id = frigate;
    f.collect();
    expect(f.roster.friendly.size() == 1, "U-12 gate: a carrier with contained bars lists its rider");
}

void test_fog_policy_applies_to_the_hostile_tray_only() {
    Fixture f;
    f.instances = {instance(2, vader, me), instance(4, vader, enemy)};
    f.visible = {2};
    f.collect();
    expect(f.roster.friendly.size() == 1, "an own hero needs no sight");
    expect(f.roster.hostile.size() == 1, "retail 10-20 (U-12): an unseen hostile hero shows at once by default");
    f.policy.hostile_requires_sight = true;
    f.collect();
    expect(f.roster.hostile.empty(), "the fog policy can require sight");
}

void test_generic_hero_heads_and_company_transport() {
    Fixture f;
    constexpr tactical::TypeId hidden_generic = 401, explicit_head = 402;
    f.types_.add({hidden_generic, false, true, false, false});
    f.types_.add({explicit_head, false, false, false, true});
    f.types_.finish();
    auto carrier = instance(10, gunship, me, 0.5);
    auto generic_rider = rider(11, generic, 10);
    generic_rider.named_hero = false;
    generic_rider.generic_hero = true;
    carrier.contained = {generic_rider, rider(12, hidden_generic, 10)};
    f.instances = {instance(2, generic, me), instance(3, hidden_generic, me),
                   instance(4, vader, me), instance(5, explicit_head, me), carrier};
    f.collect();
    expect(f.roster.friendly.size() == 4, "WHE-80: named or explicit head admits a portrait; generic alone does not");
    const auto& carried = f.roster.friendly.front();
    expect(carried.hero == 11 && carried.represented == 10 && carried.type == generic,
        "a generic company rider supplies its own portrait and represents its unflagged transport");
    expect(carried.health == 0.5F, "the generic rider uses transport health");
    expect(f.roster.friendly.back().hero == 2 && f.roster.friendly.back().represented == 2,
        "a standalone generic head represents itself");
    ClickEffects effects;
    effects.click(f, 11, false, false, false);
    expect(effects.selection.units() == std::vector<sim::EntityId>{10}, "a generic rider portrait selects its transport");
}

void test_named_transport_lists_itself_instead_of_its_riders() {
    Fixture f;
    constexpr tactical::TypeId named_transport = 403, nonhero_transport = 404, named_flagship = 405;
    f.types_.add({named_transport, true, false, true, false, true});
    f.types_.add({nonhero_transport, false, false, true, false, true});
    f.types_.add({named_flagship, true, false, true, false, false});
    f.types_.finish();
    auto ship = instance(10, named_transport, me);
    ship.contained = {rider(11, vader, 10)};
    auto other = instance(20, nonhero_transport, me);
    other.contained = {rider(21, tyber, 20)};
    auto flagship = instance(30, named_flagship, me);
    flagship.contained = {rider(31, vader, 30)};
    f.instances = {ship, other, flagship};
    f.collect();
    expect(f.roster.friendly.size() == 4, "WHE-81: a named transport contributes one icon, while an unnamed transport lists its rider");
    const auto has = [&](sim::EntityId id) {
        return std::any_of(f.roster.friendly.begin(), f.roster.friendly.end(), [id](const auto& entry) { return entry.hero == id; });
    };
    expect(has(10) && !has(11) && has(21) && has(30) && has(31),
        "WHE-81: the transport branch keeps the carrier identity and leaves nontransport flagships unchanged");
    ClickEffects effects;
    effects.click(f, 10, false, false, false);
    expect(effects.selection.units() == std::vector<sim::EntityId>{10}, "the named transport icon selects its ship");

    auto second = instance(40, named_transport, me);
    second.contained = {rider(41, tyber, 40)};
    f.instances = {ship, second};
    f.collect();
    const auto first_peer = f.roster;
    ui::HeroRoster second_peer;
    ui::collect_heroes({f.instances, f.players_, ally, f.visible, &f.types_, nullptr, &f.squadron_of}, f.policy, second_peer);
    expect(f.instances.size() == 2 && f.instances[0].contained.size() == 1 && f.instances[1].contained.size() == 1
        && first_peer.friendly.size() == 2 && second_peer == first_peer,
        "two allied views see one entry for each spatial ship and preserve both carried identities");
}

void test_named_transports_in_two_battle_sessions() {
    constexpr tactical::TypeId ship_type = 403;
    tactical::TacticalSetup setup;
    setup.seed = 9670;
    setup.first_free_entity_id = 100;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 1, 1, tactical::player_flag_commandable}};
    for (const auto& [ship_id, rider_id, rider_type] : {std::tuple{10U, 11U, vader}, std::tuple{20U, 21U, tyber}}) {
        tactical::UnitState ship;
        ship.entity_id = ship_id;
        ship.type_id = ship_type;
        ship.owner = me;
        ship.position.x = sim::math::Fixed::from_integer(ship_id).value();
        ship.contained = {rider(rider_id, rider_type, ship_id)};
        setup.units.push_back(ship);
    }
    ui::HeroTypeTable table = types();
    table.add({ship_type, true, false, true, false, true});
    table.finish();
    ui::HeroRoster reference;
    for (const auto local : {me, ally}) {
        auto created = tactical::TacticalSession::create(setup);
        expect(static_cast<bool>(created), "the two-seat battle fixture creates a tactical session");
        if (!created) { std::cerr << created.error().message << '\n'; return; }
        auto battle = std::move(created).value();
        const sim::InlineExecutor executor;
        const auto tick = battle.step(executor);
        expect(static_cast<bool>(tick), "the battle fixture advances");
        if (!tick) return;
        const auto snapshot = tick.value().snapshot;
        expect(snapshot && snapshot->instances().size() == 2, "the battle has one spatial object per hero");
        if (!snapshot || snapshot->instances().size() != 2) return;
        expect(snapshot->instances()[0].contained.size() == 1 && snapshot->instances()[1].contained.size() == 1,
            "both hero identities persist inside their ships");
        ui::HeroRoster roster;
        ui::collect_heroes({snapshot->instances(), snapshot->relations(), local, {}, &table, nullptr, nullptr}, {}, roster);
        expect(roster.friendly.size() == 2, "each battle view shows one portrait per hero ship");
        if (local == me) reference = roster;
        else expect(roster == reference, "the two allied battle views publish the same roster");
    }
}

void test_directed_hero_sides() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}, {3, 3, 3, 0}};
    tactical::TacticalContent content;
    content.combat.campaign_relations = {{1, 4, 0, 0}, {2, 4, 0, 4}, {4, 2, 2, 0}};
    auto battle = tactical::TacticalSession::create(setup, content);
    expect(static_cast<bool>(battle), "create a three-player battle for the hero tray");
    if (!battle) return;
    const auto snapshot = battle.value().snapshot();
    Fixture f;
    f.instances = {instance(10, vader, 3), instance(20, tyber, 2)};
    f.visible = {10, 20};
    const auto collect = [&](tactical::PlayerId local) {
        ui::collect_heroes({f.instances, snapshot->relations(), local, f.visible, &f.types_, nullptr, nullptr}, f.policy, f.roster);
    };
    collect(1);
    expect(f.roster.friendly.empty() && f.roster.hostile.size() == 1 && f.roster.hostile.front().hero == 20,
        "a neutral hero appears on neither side");
    collect(2);
    expect(f.roster.friendly.size() == 1 && f.roster.hostile.size() == 1, "an enemy hero has a hostile icon");
    collect(3);
    expect(f.roster.friendly.size() == 2 && f.roster.hostile.empty(), "the reverse alliance puts both heroes together");
}

void test_capacity_and_duplicates() {
    Fixture f;
    for (sim::EntityId id = 1; id <= 14; ++id) f.instances.push_back(instance(id, vader, me));
    for (const auto& entry : f.instances) f.visible.push_back(entry.entity_id);
    f.collect();
    expect(f.roster.friendly.size() == ui::hero_tray_capacity, "a side holds the code capacity of 11");
    expect(f.roster.friendly.front().hero == 14 && f.roster.friendly.back().hero == 4,
        "WHE-71/72: the oldest are left out and the newest come first");
    f.instances.pop_back();
    f.collect();
    expect(f.roster.friendly.front().hero == 13 && f.roster.friendly.back().hero == 3,
        "WHE-72: when a hero dies the rest close up and an older hero returns");
    f.policy.capacity = 6;
    f.collect();
    expect(f.roster.friendly.size() == 6, "the capacity is a policy value (the shell layout clamp)");
    Fixture g;
    auto carrier = instance(10, frigate, me);
    carrier.contained = {rider(2, vader, 10)};
    g.instances = {instance(2, vader, me), carrier};
    g.visible = {2, 10};
    g.collect();
    expect(g.roster.friendly.size() == 1, "one hero id is listed once");
}

void test_coop_squadron_heroes_share_one_icon() {
    Fixture f;
    f.instances = {instance(10, vader, me), instance(11, vader, me), instance(12, tyber, me),
                   instance(20, tyber, ally), instance(30, vader, me)};
    f.squadron_of = {{10, 100}, {11, 100}, {12, 100}};
    f.collect();
    expect(f.roster.friendly.size() == 3, "two co-op seats show one squadron icon and distinct heroes");
    expect(f.roster.friendly.back().hero == 10, "the first surviving member supplies the portrait");
    f.instances.erase(f.instances.begin());
    f.collect();
    expect(f.roster.friendly.size() == 3 && f.roster.friendly.back().hero == 11,
           "the icon remains when its represented member dies");
}

void test_automatic_highlight() {
    // WHE-46 (#9412): the highlight follows the authored automatic activation style of a live, uncancelled special
    // ability (the session publishes it as automatic_special_ability), never the autofire toggle.
    Fixture f;
    auto toggled = instance(2, vader, me);
    tactical::AbilityStatus ability;
    ability.supports_autofire = true;
    ability.autofire = true;
    toggled.abilities = {ability};
    auto automatic = instance(4, vader, me);
    automatic.automatic_special_ability = true;
    f.instances = {toggled, automatic};
    f.visible = {2, 4};
    f.collect();
    expect(f.roster.friendly.size() == 2, "both heroes show");
    bool toggled_lit = false, automatic_lit = false;
    for (const auto& entry : f.roster.friendly) {
        if (entry.hero == 2) toggled_lit = entry.automatic;
        if (entry.hero == 4) automatic_lit = entry.automatic;
    }
    expect(!toggled_lit, "an ability that is only on autofire does not highlight");
    expect(automatic_lit, "WHE-46: an automatic activation style highlights the hero");
    f.instances[1].automatic_special_ability = false;
    f.collect();
    for (const auto& entry : f.roster.friendly) expect(!entry.automatic, "a cancelled or absent automatic ability leaves the slot plain");
}

void test_steady_state_is_stable() {
    Fixture f;
    f.instances = {instance(2, vader, me), instance(4, vader, enemy)};
    f.visible = {2, 4};
    f.collect();
    const ui::HeroRoster first = f.roster;
    const auto* storage = f.roster.friendly.data();
    f.collect();
    expect(f.roster == first, "an unchanged snapshot gives an equal roster (the view's dirty check)");
    expect(f.roster.friendly.data() == storage, "a repeat collection reuses its storage");
    f.instances[0].durability->hull = sim::math::Fixed::from_raw(sim::math::Fixed::scale * 40);
    f.collect();
    expect(!(f.roster == first), "a health change makes the roster differ");
}

} // namespace

int main() {
    test_click_dispatch_recollects_a_changed_carrier();
    test_click_dispatch_rejects_dead_and_changed_owner_carriers();
    test_click_dispatch_requires_sight_of_both_craft_and_command_container();
    test_click_dispatch_does_not_select_a_teammates_hero();
    test_standalone_heroes_by_side();
    test_neutral_and_non_heroes_have_no_icon();
    test_carried_hero_stands_for_its_carrier();
    test_current_roster_rebinds_and_removes_heroes();
    test_nested_riders_and_contained_bar_gate();
    test_fog_policy_applies_to_the_hostile_tray_only();
    test_generic_hero_heads_and_company_transport();
    test_named_transport_lists_itself_instead_of_its_riders();
    test_named_transports_in_two_battle_sessions();
    test_directed_hero_sides();
    test_capacity_and_duplicates();
    test_coop_squadron_heroes_share_one_icon();
    test_automatic_highlight();
    test_steady_state_is_stable();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " hero tray check(s) failed\n";
        return 1;
    }
    std::cout << "hero tray: all checks passed\n";
    return 0;
}
