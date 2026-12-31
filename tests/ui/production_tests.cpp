// #530: the command bar's station production (docs/behaviour/space-purchasing.md PU-60 to PU-67).
// The build buttons' states, the two build queues' slots and the front's percentage, the
// reinforcement pool folded by type and the credits and population texts. The Godot half
// (drawing, the pointer, the commands) runs in the viewer (tests/presentation/renderer).

#include "eawr/presentation/ui/production.hpp"
#include "eawr/core/object_type_crc.hpp"
#include "eawr/platform/campaign_tactical_view.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include "eawr/presentation/ui/ability_buttons.hpp"
#include "eawr/sim/tactical/land_session.hpp"
#include "ui_test_support.hpp"
#include "../../apps/viewer/src/station_cards.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>
#include <cstdlib>
#include <new>

namespace allocation_probe {
bool armed{};
std::size_t count{};
}

void* operator new(const std::size_t size) {
    if (allocation_probe::armed) ++allocation_probe::count;
    if (void* memory = std::malloc(size == 0 ? 1 : size)) return memory;
    throw std::bad_alloc();
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace {
using namespace eawr;
namespace ui = presentation::ui;
namespace tactical = sim::tactical;
using sim::math::Fixed;
using test::ui::expect;

constexpr tactical::TypeId x_wing = 10;
constexpr tactical::TypeId y_wing = 11;
constexpr tactical::TypeId upgrade = 12;

Fixed credits(const std::int64_t whole) { return Fixed::from_raw(whole * Fixed::scale); }

tactical::StationMenu menu() {
    tactical::StationMenu result;
    result.options = {
        {x_wing, tactical::BuildKind::unit, tactical::BuildQueue::units, credits(500), 450, 450, 1, true},
        {y_wing, tactical::BuildKind::unit, tactical::BuildQueue::units, credits(550), 510, 510, 1, true},
        {upgrade, tactical::BuildKind::upgrade, tactical::BuildQueue::upgrades, credits(1000), 900, 900, 0, false}};
    return result;
}

void test_station_affiliation() {
    const auto buyer = core::object_type_crc("Blue");
    expect(ui::station_card_affiliated("blue", buyer)
        && ui::station_card_affiliated("Red,\tBLUE Green", buyer), "PU-11: any whole faction name matches");
    expect(!ui::station_card_affiliated("Neutral", buyer) && !ui::station_card_affiliated("Red, BlueTeam", buyer)
        && !ui::station_card_affiliated("  ", buyer) && !ui::station_card_affiliated("", buyer),
        "PU-11: neutral, another faction and partial names do not match; an empty list counts as neutral");
    auto allied = menu();
    allied.faction = core::object_type_crc("Red");
    const auto visible = ui::layout_build_buttons(allied, credits(6000), {0, 0}, 5, 2, [&](const auto& option) {
        return ui::BuildOptionState{ui::station_card_affiliated(option.type == x_wing ? "Red" : "Blue", buyer), true};
    });
    expect(visible.size() == 2 && visible[0].option == 1 && visible[1].type == upgrade,
        "PU-11: the buyer determines visibility, skipped cards leave room for upgrades");
    test::ui::TempTree tree("station-affiliation");
    test::ui::write_text(tree.root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>ships.xml</File></Game_Object_Files>");
    test::ui::write_text(tree.root / "XML/ships.xml", R"xml(<Units>
        <SpaceUnit Name="Base"><Affiliation>Red, Blue</Affiliation></SpaceUnit>
        <SpaceUnit Name="Child"><Variant_Of_Existing_Type>Base</Variant_Of_Existing_Type></SpaceUnit>
        <SpaceUnit Name="Override"><Variant_Of_Existing_Type>Base</Variant_Of_Existing_Type><Affiliation>Neutral</Affiliation></SpaceUnit>
        <GroundCompany Name="Squad"><Affiliation>Blue, Green</Affiliation></GroundCompany>
        <GroundCompany Name="Inherited"><Variant_Of_Existing_Type>Squad</Variant_Of_Existing_Type></GroundCompany>
        <GroundCompany Name="Foreign"><Variant_Of_Existing_Type>Squad</Variant_Of_Existing_Type><Affiliation>Red</Affiliation></GroundCompany>
        <GroundCompany Name="Unaligned"/>
        </Units>)xml");
    const std::array mounts{vfs::MountSpec{"base", tree.root, "data", {}}};
    auto mounted = vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "station fixture mounts");
    if (!mounted) return;
    auto loaded = data::load_catalog(mounted.value(), data::Profile::foc);
    expect(static_cast<bool>(loaded), "station fixture loads");
    if (!loaded) return;
    const auto child = loaded.value().catalog.resolve("Child");
    const auto other = loaded.value().catalog.resolve("Override");
    expect(child && ui::station_card_affiliated(child.value().single_text("Affiliation"), buyer)
        && other && !ui::station_card_affiliated(other.value().single_text("Affiliation"), buyer),
        "PU-11: inherited affiliation applies until the variant replaces it");

    units::UnitTables tables;
    tables.domain = tactical::BattleDomain::land;
    auto station = menu();
    const std::array names{"Foreign", "Unaligned", "Inherited"};
    for (std::size_t i = 0; i < names.size(); ++i) {
        tables.land_companies.emplace_back().id = names[i];
        station.options[i].type = core::object_type_crc(names[i]);
    }
    const auto cards = [&] {
        presentation::godot_backend::StationCardAffiliations affiliations;
        affiliations.rebuild(tables, &loaded.value().catalog, std::span{&station, 1});
        return ui::layout_build_buttons(station, credits(6000), {0, 0}, 5, 1, [&](const auto& option) {
            return affiliations.state(option.type, buyer, &option, {});
        });
    };
    const auto land = cards();
    expect(land.size() == 1 && land.front().option == 2 && land.front().slot == 0,
        "Land companies use their own inherited affiliation, skipping foreign and unaffiliated rows before layout");

    tables.domain = tactical::BattleDomain::space;
    tables.campaign_scene = true;
    tables.land_companies.clear();
    for (const auto name : names) tables.units.emplace_back().id = name;
    tables.units[0].affiliation = "Red";
    tables.units[2].affiliation = "Blue";
    const auto campaign = cards();
    expect(campaign.size() == 1 && campaign.front().option == 0,
        "Campaign station cards retain the first seller entry regardless of affiliation");

    const auto owner = core::object_type_crc("Red");
    tactical::EconomyRules rules;
    auto red = menu();
    red.station = 42;
    red.faction = owner;
    red.options.resize(2);
    red.options[0].type = core::object_type_crc("A");
    red.options[1].type = core::object_type_crc("Shared");
    auto blue = red;
    blue.faction = buyer;
    blue.options[0].type = core::object_type_crc("Shared");
    blue.options[1].type = core::object_type_crc("B");
    rules.menus = owner < buyer ? std::vector{red, blue} : std::vector{blue, red};
    const auto* seller = rules.producer_menu(42, owner, buyer);
    const auto* offers = rules.menu(42, buyer);
    expect(seller && offers && seller != offers, "PU-11: distinct buyer and owner groups");
    if (!seller || !offers) return;
    const std::array ids{"A", "Shared", "B"};
    tables.units.clear();
    for (const auto* name : ids) {
        auto& row = tables.units.emplace_back();
        row.id = name;
        row.affiliation = "Blue";
    }
    presentation::godot_backend::StationCardAffiliations index;
    for (const auto domain : {tactical::BattleDomain::space, tactical::BattleDomain::land}) {
        tables.domain = domain;
        tables.campaign_scene = true;
        index.rebuild(tables, &loaded.value().catalog, rules.menus);
        expect(index.menu(rules, 42, buyer, seller) == seller
            && index.state(red.options.front().type, buyer, nullptr, {}).enabled,
            "Campaign keeps the seller group and the original button state");
        tables.campaign_scene = false;
        index.rebuild(tables, &loaded.value().catalog, rules.menus);
        const auto* shown = index.menu(rules, 42, buyer, seller);
        expect(shown == offers, "PU-11: both skirmish domains choose the buyer group");
        if (!shown) continue;
        const auto buttons = ui::layout_build_buttons(*shown, credits(6000), {0, 0}, 5, 2, [&](const auto& option) {
            return index.state(option.type, buyer, seller->find(option.type), {});
        });
        expect(buttons.size() == 2 && buttons[0].type == core::object_type_crc("Shared") && buttons[0].enabled
            && buttons[1].type == core::object_type_crc("B") && !buttons[1].enabled,
            "PU-11: buyer sees Shared and B, owner can only queue Shared");
    }
    tables.units[1].affiliation.clear();
    index.rebuild(tables, &loaded.value().catalog, rules.menus);
    const auto placeholder = index.state(offers->options.front().type, buyer, &seller->options.back(), {});
    expect(placeholder.visible && !placeholder.enabled, "PU-11: missing catalog object stays visible and disabled");
    rules.menus = {red};
    expect(!index.menu(rules, 42, buyer, &rules.menus.front()) && rules.producer_menu(42, owner, buyer),
        "PU-11: an owner-only list supplies no buyer cards but still resolves queued purchases");
}

void test_buttons() {
    auto gated_menu = menu();
    gated_menu.options[0].available = false;
    gated_menu.options[0].disabled_reason = "Unsupported primary weapon.";
    const auto gated = ui::layout_build_buttons(gated_menu, credits(6000), {0, 0}, 5, 24);
    expect(gated.size() == 3 && !gated[0].enabled && gated[0].disabled_reason == "Unsupported primary weapon."
        && gated[1].enabled, "RG-04: gated entry remains visible with its reason; supported neighbors stay buyable");
    const auto buttons = ui::layout_build_buttons(menu(), credits(6000), {0, 0}, 5, 24);
    expect(buttons.size() == 3, "PU-60: one button per option");
    expect(buttons[0].slot == 0 && buttons[1].slot == 1 && buttons[2].slot == 2, "PU-60: in list order");
    expect(buttons[0].enabled && buttons[1].enabled, "PU-61: affordable units with room are enabled");
    expect(!buttons[2].enabled && buttons[2].state == ui::BuildButtonState::normal, "PU-20: an upgrade shows disabled");
    expect(buttons[0].price == 500 && buttons[1].price == 550, "PU-62: the price in whole credits");

    const auto poor = ui::layout_build_buttons(menu(), Fixed::from_raw(credits(550).raw() - 1), {0, 0}, 5, 24);
    expect(poor[0].enabled && !poor[1].enabled && poor[1].state == ui::BuildButtonState::unaffordable,
           "PU-61: 549.99 credits buy an X-wing, not a Y-wing");
    const auto full = ui::layout_build_buttons(menu(), credits(6000), {5, 0}, 5, 24);
    expect(!full[0].enabled && full[0].state == ui::BuildButtonState::queue_full, "PU-61: a full unit queue");
    const auto both = ui::layout_build_buttons(menu(), credits(100), {5, 0}, 5, 24);
    expect(both[0].state == ui::BuildButtonState::unaffordable && !both[0].room,
           "PU-61, PU-62: unaffordable wins over a full queue; the price still shows no room");
    const auto billed_later = ui::layout_build_buttons(menu(), Fixed{}, {0, 0}, 5, 24, {}, true);
    expect(billed_later[0].enabled && billed_later[0].state == ui::BuildButtonState::normal,
           "PU-15: under pay-as-you-go no option is unaffordable");
    expect(ui::layout_build_buttons(menu(), credits(6000), {0, 0}, 5, 2).size() == 2, "PU-60: no more than the slots");
}

void test_queue() {
    std::array<std::vector<tactical::QueueEntry>, tactical::build_queue_count> queues;
    queues[0] = {{x_wing, 1, credits(500), 450, 460, 12}, {y_wing, 1, credits(550), 510, 0, 13}};
    auto slots = ui::layout_build_queue(queues, 235);
    expect(slots.size() == 2, "PU-63: every entry");
    expect(slots[0].entry_id == 12 && slots[1].entry_id == 13, "PU-17: rendered slots retain the purchase identity");
    ui::TacticalIntent cancel;
    cancel.verb = ui::TacticalVerb::cancel;
    cancel.queue = slots[1].queue;
    cancel.queue_entry_id = slots[1].entry_id;
    ui::CommandScheduler scheduler(1);
    expect(static_cast<bool>(scheduler.issue(cancel)) && static_cast<bool>(scheduler.issue(cancel)),
        "PU-17: two clicks on the displayed entry enter the command scheduler");
    queues[0].erase(queues[0].begin());
    const auto commands = scheduler.take(1);
    expect(commands.size() == 2 && std::get<tactical::CancelPayload>(commands[0].payload).entry_id == 13
        && commands[0].payload == commands[1].payload,
        "PU-17: a shifted snapshot cannot retarget queued clicks to a different identity");
    queues[0].insert(queues[0].begin(), {x_wing, 1, credits(500), 450, 460, 12});
    cancel.queue_entry_id = 0;
    expect(!scheduler.issue(cancel), "PU-17: UI never falls back to index cancellation");
    expect(slots[0].component == 5 && slots[1].component == 6, "PU-63: units take tqueue05 on");
    expect(slots[0].percent == "50%" && slots[0].progress == 0.5, "PU-64: the front at 225 of 450 frames");
    expect(!slots[1].percent && slots[1].progress == 1.0, "PU-64: the others show full and no text");
    slots = ui::layout_build_queue(queues, 10);
    expect(slots[0].percent == "0%", "PU-64: just queued");
    slots = ui::layout_build_queue(queues, 459);
    expect(slots[0].percent == "99%", "PU-64: the text truncates");
    queues[1] = {{upgrade, 1, credits(1000), 900, 1000}};
    slots = ui::layout_build_queue(queues, 100);
    expect(slots.size() == 3 && slots[0].component == 0 && slots[0].queue == tactical::BuildQueue::upgrades,
           "PU-63: upgrades take tqueue00 on, first in component order");
    expect(ui::queue_component(tactical::BuildQueue::units, 5) == std::nullopt, "PU-63: five slots per queue");

    queues[0].insert(queues[0].begin() + 1, {x_wing, 1, credits(375), 450, 0, 14});
    queues[1].push_back({upgrade, 1, credits(850), 900, 0, 15});
    slots = ui::layout_build_queue(queues, 235, 5);
    expect(slots.size() == 5 && slots[2].entry_id == 12 && slots[3].entry_id == 14, "plain repeats stay separate");
    slots = ui::layout_build_queue(queues, 235, 6);
    expect(slots.size() == 3 && slots[0].count == 2 && slots[0].entry_id == 15 && slots[0].refund == 850,
        "upgrade stacks retain the last purchase");
    expect(slots[1].count == 2 && slots[1].entry_id == 14 && slots[1].refund == 375 && slots[1].percent == "50%",
        "the front keeps its dial while cancellation targets the second purchase");
    for (auto& queue : queues) {
        queue.insert(queue.begin() + 2, {queue.front().type, 1, credits(99), 450, 0, 0});
    }
    slots = ui::layout_build_queue(queues, 235, 15);
    expect(slots[0].count == 3 && slots[0].entry_id == 15 && slots[0].refund == 850
        && slots[1].count == 3 && slots[1].entry_id == 14 && slots[1].refund == 375,
        "pending tails leave the last confirmed research and unit cancellable");
    for (auto& queue : queues) queue[2].station = 2;
    slots = ui::layout_build_queue(queues, 235, 15);
    expect(slots.size() == 5 && slots[1].entry_id == 0 && slots[1].refund == 0 && slots[3].entry_id == 0,
        "a second station has its own pending icon without a refund");
    for (auto& queue : queues) queue.erase(queue.begin() + 2);
    for (const auto type : {x_wing, y_wing, x_wing, y_wing, y_wing})
        queues[0].push_back({type, 1, credits(400), 450, 0, 20U + queues[0].size()});
    slots = ui::layout_build_queue(queues, 235, 8);
    expect(slots.size() == 6 && slots.back().component == 9 && slots.back().hidden == 3
        && slots.back().entry_id == 27 && slots.back().type == y_wing && !slots.back().percent,
        "four runs plus all hidden entries, targeting the last identity");
    queues[0].push_back({x_wing, 1, credits(99), 450, 0, 0});
    slots = ui::layout_build_queue(queues, 235, 15);
    expect(slots.back().hidden == 4 && slots.back().entry_id == 27 && slots.back().type == y_wing
        && slots.back().refund == 400, "pending overflow tail skips back to the confirmed type and price");
    for (auto& entry : queues[0]) entry.entry_id = 0;
    slots = ui::layout_build_queue(queues, 235, 15);
    expect(!slots.back().entry_id && !slots.back().refund, "all pending overflow offers no cancellation");
}

void test_menu_limits() {
    auto options = menu();
    options.options[2].available = true;
    options.options[2].requirements.current_allies = 1;
    tactical::ProductionCounts research;
    auto hero = options.options[0];
    hero.requirements.current_player = 1;
    tactical::ProductionCounts hero_counts;
    const auto read_counts = [&](const tactical::TypeId type) {
        return type == upgrade ? research : type == x_wing ? hero_counts : tactical::ProductionCounts{};
    };
    const auto layout = [&](const std::size_t slots = 24) {
        return ui::layout_build_buttons(options, credits(6000), {0, 0}, 5, slots,
            [&](const auto& option) { return ui::build_option_state(option, read_counts); });
    };
    research.current_allies = research.queued_allies = 1;
    auto cards = layout();
    expect(cards.size() == 3 && !cards[2].enabled,
        "WPR-62: allied queued research stays visible and disabled");
    research = {};
    expect(layout()[2].enabled, "WPR-62: cancel releases research reservation");
    research.current_allies = 1;
    cards = layout();
    expect(cards.size() == 2 && cards[0].type == x_wing && cards[1].type == y_wing,
        "WPR-61: completed research is absent; remaining order stays stable");
    hero_counts.current_player = hero_counts.current_allies = 1;
    expect(!ui::build_option_state(hero, read_counts).visible,
        "WPR-61: pooled hero hides its purchase option");
    hero_counts.owned_player = 1;
    expect(!ui::build_option_state(hero, read_counts).visible,
        "WPR-61: deployed hero remains hidden with its logical purchase identity");
    hero_counts = {}; hero_counts.lifetime_player = 1;
    expect(ui::build_option_state(hero, read_counts).visible,
        "WPR-62: hero death releases current limit even after a completed purchase");
    auto use = hero;
    hero_counts.current_player = hero_counts.current_allies = 1;
    expect(!ui::build_option_state(use, read_counts).visible, "WPR-62: held superweapon use hides");
    hero_counts.current_player = 0;
    expect(ui::build_option_state(use, read_counts).visible,
        "WPR-62: spending own use reoffers even while an ally holds another use");
    use.requirements.current_player.reset(); use.requirements.lifetime_player = 1;
    hero_counts.lifetime_player = 1;
    expect(!ui::build_option_state(use, read_counts).visible, "WPR-61: lifetime limit stays hidden after consumption");
    use.requirements.lifetime_player.reset(); use.requirements.current_player = 0;
    hero_counts = {};
    expect(!ui::build_option_state(use, read_counts).visible, "WPR-61: authored zero hides at zero ownership");
    options.options[0].requirements.current_player = 1;
    hero_counts.current_player = hero_counts.current_allies = 1;
    cards = layout(1);
    expect(cards.size() == 1 && cards[0].type == y_wing && cards[0].slot == 0 && cards[0].option == 1,
        "WPR-60: hidden entries do not consume slots; click retains authored option index");
    auto successor = options.options[1]; successor.higher_upgrades = {upgrade};
    expect(!ui::build_option_state(successor, read_counts).visible,
        "WPR-63: an allied completed successor keeps removed lower research hidden");
    research.queued_allies = 1;
    expect(ui::build_option_state(successor, read_counts).visible,
        "WPR-63: a queued successor is not completed ownership");
    successor.higher_upgrades.clear(); successor.requirements.prerequisites = {upgrade};
    expect(!ui::build_option_state(successor, read_counts).visible,
        "WPR-63: a queued prerequisite does not expose the option");
    research.queued_allies = 0;
    const auto allied_prerequisite = ui::build_option_state(successor, read_counts);
    expect(allied_prerequisite.visible && allied_prerequisite.enabled,
        "WPR-33/63: a teammate who owns no copy may buy against an allied prerequisite");
    // #3924: the shared station's level-up is one at a time for the whole team (Build_Limit_Current_For_All_Allies 1).
    auto level_up = successor;
    level_up.requirements.current_allies = 1;
    tactical::ProductionCounts level_counts;
    const auto read_level = [&](const tactical::TypeId type) {
        return type == upgrade ? research : type == level_up.type ? level_counts : tactical::ProductionCounts{};
    };
    expect(ui::build_option_state(level_up, read_level).enabled, "#3924: teammate B may start the idle level-up");
    level_counts.current_allies = level_counts.queued_allies = 1;
    auto queued_level = ui::build_option_state(level_up, read_level);
    expect(queued_level.visible && !queued_level.enabled,
        "#3924: teammate A's queued level-up shows teammate B the card disabled");
    level_counts = {};
    expect(ui::build_option_state(level_up, read_level).enabled, "#3924: cancel releases the team reservation");
}

void test_land_research() {
    // Dual and GroundFirst resolve to the same owner-only yield on the mine.
    constexpr tactical::TypeId dual = 20, ground_first = 21, shared = 22, replacement = 23;
    tactical::IncomeModifier yield;
    yield.target_source = 10;
    yield.stacking_category = 7;
    yield.percentage = Fixed::from_ratio(1, 2).value();
    tactical::EconomyRules rules;
    for (const auto type : {dual, ground_first, shared, replacement}) {
        auto& profile = rules.upgrades.emplace_back();
        profile.type = type;
        if (type == replacement) {
            profile.removes_previous = ground_first;
        } else {
            profile.income_modifiers.push_back(yield);
            profile.income_modifiers.front().all_allies = type == shared;
        }
    }

    const std::array<tactical::SnapshotPlayer, 3> players{{{1, 1}, {2, 1}, {3, 2}}};
    const auto allied = [&](const tactical::PlayerId left, const tactical::PlayerId right) {
        return tactical::players_allied(players, left, right);
    };
    const auto check = [&](auto ledgers) {
        ledgers[0].player = 1;
        ledgers[1].player = 2;
        ledgers[2].player = 3;
        const auto blocked = [&](const tactical::TypeId type, const tactical::PlayerId seller) {
            return tactical::redundant_land_research(rules, ledgers, type, 1, seller, allied);
        };
        expect(!blocked(ground_first, 1) && blocked(ground_first, 2) && !blocked(shared, 2),
            "only the buyer's own seller offers owner-only research on a shared menu");
        auto& queue = ledgers[0].queues[static_cast<std::size_t>(tactical::BuildQueue::upgrades)];
        queue.push_back({dual, 1});
        expect(!blocked(ground_first, 1), "a queued equivalent is not a held yield");
        queue.clear();
        ledgers[0].completed.push_back({dual, 1});
        expect(blocked(ground_first, 1) && !blocked(shared, 1),
            "completed Dual blocks GroundFirst but leaves the allied yield available");
        ledgers[0].completed.clear();
        ledgers[1].completed.push_back({dual, 2});
        ledgers[2].completed.push_back({shared, 3});
        expect(!blocked(ground_first, 1), "an ally's private yield and an enemy's team yield do not cover the buyer");
        ledgers[1].completed.front().type = shared;
        expect(blocked(ground_first, 1), "a completed allied yield covers the buyer's mine");
        ledgers[1].completed.front().type = replacement;
        expect(blocked(ground_first, 1), "a held replacement still blocks the removed type");
    };
    check(std::array<tactical::EconomyView, 3>{});
    check(std::array<tactical::PlayerEconomy, 3>{});
}

void test_pool() {
    const std::vector<tactical::TypeId> pool{y_wing, x_wing, y_wing, y_wing};
    const auto value = [](const tactical::TypeId type) { return type == y_wing ? 2U : 1U; };
    auto slots = ui::layout_pool(pool, 20, 25, value);
    expect(slots.size() == 2 && slots[0].type == x_wing && slots[1].type == y_wing,
        "WR-08/EUS-14: traverse grouped definition identities, independently of completion order");
    expect(slots[1].count == 3 && slots[1].text == "x3" && slots[0].text.empty(), "PU-66: x<n> for more than one");
    expect(slots[0].enabled && slots[1].enabled, "PU-66: room for both");
    slots = ui::layout_pool(pool, 24, 25, value);
    expect(slots[0].enabled && !slots[1].enabled, "PU-66: a type whose population exceeds the room is disabled");
    const auto same = [](const auto& left, const auto& right) {
        return std::equal(left.begin(), left.end(), right.begin(), right.end(), [](const auto& a, const auto& b) {
            return a.slot == b.slot && a.type == b.type && a.count == b.count && a.text == b.text && a.enabled == b.enabled;
        });
    };
    const std::vector<tactical::TypeId> reversed{x_wing, y_wing, y_wing, y_wing};
    for (const auto limit : {0U, 1U, 2U, 20U}) {
        expect(same(ui::layout_pool(pool, 24, 25, value, limit), ui::layout_pool(reversed, 24, 25, value, limit)),
            "WR-08/EUS-14: completion order cannot change slots or admitted types at a slot limit");
    }
    const auto single = ui::layout_pool(std::vector<tactical::TypeId>{y_wing, x_wing}, 24, 25, value);
    expect(single.size() == 2 && single[0].type == slots[0].type && single[1].type == slots[1].type
        && single[1].count == 1 && single[1].text.empty(),
        "WR-09: copies change counts and labels without shifting other types");
    const auto removed = ui::layout_pool(std::vector<tactical::TypeId>{y_wing}, 24, 25, value);
    const auto rebuilt = ui::layout_pool(std::vector<tactical::TypeId>{y_wing, x_wing}, 24, 25, value);
    expect(removed.size() == 1 && removed[0].type == y_wing && same(rebuilt, single),
        "WR-08/EUS-14: rebuilding a removed type restores its definition-key position");
    const auto over_cap = ui::layout_pool(pool, 30, 25, [](const auto type) { return type == x_wing ? 0U : 2U; });
    expect(over_cap[0].enabled && !over_cap[1].enabled,
        "WR-09: zero-population types remain enabled even above the cap");
    expect(ui::layout_pool({}, 0, 25, value).empty(), "WR-09: an empty pool clears every slot");
    expect(ui::pool_rows(0) == 0 && ui::pool_rows(4) == 0 && ui::pool_rows(5) == 1 && ui::pool_rows(20) == 4
               && ui::pool_rows(40) == 4,
           "PU-67: rows past the first");
}

void test_pending_drop_retry() {
    // The first drop is refused at tick 0. A second press and release arrive after
    // handoff, before the next snapshot. The authoritative pool never changed.
    for (const tactical::TypeId second : {5U, 6U}) {
        tactical::EconomyView ledger;
        ledger.pool = {1, 2, 3, 4, 5, second};
        ledger.pool_tokens = {11, 12, 13, 14, 15, 16};
        ledger.population_cap = 2;
        tactical::BuildOption option;
        option.population = 1;
        const auto option_of = [&](sim::EntityId, tactical::TypeId) { return &option; };
        ui::CommandScheduler scheduler(1);
        scheduler.present_snapshot(0);
        ui::TacticalIntent drop;
        drop.verb = ui::TacticalVerb::reinforce;
        drop.type = 5;
        drop.reinforcement_token = 15;
        expect(static_cast<bool>(scheduler.issue(drop)), "first pool drop queued");
        const auto before = ui::pending_economy(ledger, scheduler.reservations(), option_of, 0);
        ui::PoolLayoutCache cache;
        expect(cache.refresh(before, scheduler.reservation_revision())
            && before.pool_tokens == std::vector<std::uint64_t>{11, 12, 13, 14, 16},
            "first drop leaves the second company available");
        static_cast<void>(scheduler.take(0));
        drop.type = second;
        drop.reinforcement_token = 16;
        expect(static_cast<bool>(scheduler.issue(drop)), "second pool drop queued after handoff");
        const auto both = ui::pending_economy(ledger, scheduler.reservations(), option_of, 0);
        expect(both.population == ledger.population_cap && both.pool.size() == 4,
            "two pending drops reserve both companies and all room");
        scheduler.present_snapshot(1);
        const auto retry = ui::pending_economy(ledger, scheduler.reservations(), option_of, 1);
        expect(retry.population == 1 && retry.pool_tokens == std::vector<std::uint64_t>{11, 12, 13, 14, 15}
            && retry.pool == std::vector<tactical::TypeId>{1, 2, 3, 4, 5},
            "a refused token returns even with a later copy pending");
        expect(cache.refresh(retry, scheduler.reservation_revision())
            && !cache.refresh(retry, scheduler.reservation_revision()),
            "one pending company replaces another of equal population and invalidates the pane once");
        const auto slots = ui::layout_pool(retry.pool, retry.population, retry.population_cap, [](auto) { return 1U; });
        expect(slots.size() == 5 && slots[4].slot == 4 && slots[4].type == 5 && slots[4].enabled,
            "the first company can be picked again on the second row");

        auto stale = scheduler.reservations();
        stale.push_back({1, 2, drop}); // duplicate token
        drop.reinforcement_token = 11; // belongs to another type
        stale.push_back({1, 3, drop});
        const auto unchanged = ui::pending_economy(ledger, stale, option_of, 1);
        expect(unchanged.pool == retry.pool && unchanged.pool_tokens == retry.pool_tokens
            && unchanged.population == retry.population, "stale or mismatched tokens cannot reserve another company");

        if (slots.size() != 5 || retry.pool_tokens.size() != 5) continue;
        drop.type = slots[4].type;
        drop.reinforcement_token = retry.pool_tokens[4];
        expect(static_cast<bool>(scheduler.issue(drop)), "retry queued while the second drop is pending");
        const auto commands = scheduler.take(1);
        expect(commands.size() == 2 && std::get<tactical::ReinforcePayload>(commands[0].payload).pool_token == 16
            && std::get<tactical::ReinforcePayload>(commands[1].payload).pool_token == 15,
            "the retry and the second drop name distinct paid entries");
    }
}

void test_land_drop_population() {
    tactical::EconomyView ledger;
    ledger.population_cap = 3;
    ledger.pool = {5, 5};
    ledger.pool_tokens = {15, 16};
    tactical::BuildOption option;
    option.population = 2;
    const auto option_of = [&](sim::EntityId, tactical::TypeId) { return &option; };
    ui::PoolLayoutCache cache;
    const auto fits = [&](const auto& view) {
        const auto slots = ui::layout_pool(view.pool, cache.population, cache.cap, [&](auto) { return option.population; });
        return slots.size() == 1 && slots.front().enabled;
    };
    expect(cache.refresh(ledger) && cache.population == 0 && fits(ledger), "paid companies in the pool use no room");
    ui::TacticalIntent drop;
    drop.verb = ui::TacticalVerb::reinforce;
    drop.type = 5;
    drop.reinforcement_token = 15;
    const std::array pending{ui::PendingCommand{0, 1, drop, true, 0}};
    const auto local = ui::pending_economy(ledger, pending, option_of, 0);
    expect(cache.refresh(local, 1) && cache.population == 2 && !fits(local), "local drop reserves room before execution");
    ledger.pool = {5};
    ledger.pool_tokens = {16};
    ++ledger.pool_version;
    const auto accepted = ui::pending_economy(ledger, pending, option_of, 1);
    const auto flight = ui::land_pool_population(accepted, 2, 3, {});
    expect(cache.refresh(accepted, 0, flight.for_slots) && ui::population_text(flight.displayed, cache.cap) == "2/3"
        && !fits(accepted) && !cache.refresh(accepted, 0, flight.for_slots),
        "accepted flight keeps its charge and the second copy stays disabled");
    const auto higher_curve = ui::land_pool_population(accepted, 2, 4, {});
    expect(higher_curve.displayed == 2 && higher_curve.for_slots == 0,
        "a lower start ceiling cannot add a new pick restriction");
    drop.reinforcement_token = 16;
    auto wide = ledger;
    wide.population_cap = 4;
    const std::array later{ui::PendingCommand{1, 2, drop, true, 1}};
    const auto overlap = ui::pending_economy(wide, later, option_of, 1);
    const auto refused = ui::pending_economy(wide, later, option_of, 2);
    expect(ui::land_pool_population(overlap, 2, 4, {}).displayed == 4 && overlap.pool.empty()
        && ui::land_pool_population(refused, 2, 4, {}).displayed == 2 && refused.pool_tokens == wide.pool_tokens,
        "refusing a later token releases only its local charge while the first company is in flight");
    ledger.population = 2;
    expect(!cache.refresh(ledger) && cache.population == 2, "full delivery transfers the same charge with no rebuild");
    ledger.population = 1;
    expect(cache.refresh(ledger) && fits(ledger), "survivor shares free room without a pool change");
    const auto mixed = ui::land_pool_population(ledger, 2, 3, {});
    expect(cache.refresh(ledger, 0, mixed.for_slots) && cache.population == 3 && !fits(ledger)
        && cache.refresh(ledger) && fits(ledger), "flight changes alone invalidate the pane");
    const auto fractional = ui::land_pool_population(ledger, 2, 3, sim::math::Fixed::from_ratio(1, 2).value());
    expect(fractional.displayed == 3 && fractional.for_slots == 1,
        "a nonzero survivor threshold leaves admission to the land check");
}

// LC-46..48, SND-39: the "no more room" line follows the points held, not the cap of the start.
void test_land_population_ceiling() {
    tactical::LandReinforcementRules rules;
    rules.base_capacity = 4;
    rules.capacities = {{7, 3}, {9, 5}};
    std::vector<tactical::TacticalInstance> units(4);
    const auto place = [&](const std::size_t index, const tactical::TypeId type, const tactical::PlayerId owner) {
        units[index].type_id = type;
        units[index].owner = owner;
    };
    place(0, 7, 1); place(1, 9, 2); place(2, 8, 1); place(3, 7, 3);
    const auto own = [](const tactical::PlayerId owner) { return owner == 1; };
    const auto team = [](const tactical::PlayerId owner) { return owner != 2; };
    expect(ui::land_population_ceiling(rules, units, 20, own) == 7, "a held point adds its capacity to the base");
    expect(ui::land_population_ceiling(rules, units, 20, team) == 10, "an ally's point counts where the caller lets it");
    expect(ui::land_population_ceiling(rules, units, 6, own) == 6, "the faction curve stays the ceiling");
    place(1, 9, 1);
    expect(ui::land_population_ceiling(rules, units, 20, own) == 12, "a captured point raises the ceiling at once");
    units[1].durability.emplace();
    expect(ui::land_population_ceiling(rules, units, 20, own) == 7, "a destroyed object grants nothing");
}

void test_campaign_pool() {
    const std::vector<tactical::ReserveView> rows{{110, x_wing, 1, true},
        {111, x_wing, 8, false}, {112, x_wing, 1, false}, {120, y_wing, 3, false}};
    const auto slots = ui::layout_campaign_pool(rows, 24, 25);
    expect(slots.size() == 2 && slots[0].type == x_wing && slots[0].count == 3
        && slots[0].text == "x3" && slots[0].enabled && slots[0].token == 112,
        "WGM-48/WR-09: same-type card chooses an unrestricted original-population identity");
    expect(!slots[1].enabled && slots[1].token == 0, "original purchase population disables a full-cap reserve");
    expect(!ui::layout_campaign_pool(rows, 26, 25)[0].enabled, "campaign admission above cap stays unavailable");
    expect(ui::layout_campaign_pool(rows, 0, 25, 1).size() == 1, "campaign slots retain shared authored capacity");
    ui::PoolLayoutCache cache;
    tactical::EconomyView economy; economy.reserves = rows;
    expect(cache.refresh(economy) && !cache.refresh(economy), "unchanged reserve facts reuse tray storage");
    economy.reserves[2].restricted = true;
    expect(cache.refresh(economy), "restriction publication changes rebuild even with unchanged pool version");

    tactical::RetreatView retreat; retreat.player = 1; retreat.auto_resolve_allowed = true;
    eawr::platform::CampaignTacticalView view; view.player = 1; view.retreat = &retreat;
    expect(!view.solver_dialog_allowed(), "missing withdrawal policy never enables a solver dialog");
    view.policy = eawr::platform::CampaignRetreatPolicy{99, false, false, false};
    expect(view.solver_dialog_allowed(), "qualified local retreat and independent policy admit the dialog");
    view.policy->story_prevented.reset();
    expect(!view.solver_dialog_allowed(), "omitted outer-fleet/container prevention facts keep the solver dialog closed");
    for (unsigned flag = 0; flag < 3; ++flag) {
        view.policy = eawr::platform::CampaignRetreatPolicy{99, flag == 0, flag == 1, flag == 2};
        expect(!view.solver_dialog_allowed(), "multiplayer, planet and story exclusions independently select direct retreat");
    }
    view.policy = eawr::platform::CampaignRetreatPolicy{99, false, false, false};
    retreat.refusal = tactical::RetreatRefusal::prevention;
    expect(!view.solver_dialog_allowed(), "retreat prevention also gates the solver dialog");
    retreat.refusal = tactical::RetreatRefusal::none; retreat.auto_resolve_allowed = false;
    expect(!view.solver_dialog_allowed(), "published native solver unavailability remains authoritative");
}

void test_retained_hover_work() {
    const std::string long_type(512, 'u');
    const std::string replacement_type(513, 'v');
    for (const bool queue : {false, true}) {
        ui::ProductionHoverCache cache;
        cache.publish(7, long_type, queue);
        const auto* retained = cache.get();
        std::size_t stable_reads{};
        allocation_probe::count = 0;
        allocation_probe::armed = true;
        for (std::size_t frame = 0; frame < 10000; ++frame) {
            const auto* hovered = cache.get();
            if (hovered && hovered == retained && hovered->type == long_type) ++stable_reads;
            cache.publish(7, long_type, queue); // unchanged motion admission
            cache.invalidate_unless([&](const ui::ProductionHover& active) {
                return active.identity == 7 && active.type == long_type && active.queue == queue;
            }); // progress/credit publication retains the same entry
        }
        allocation_probe::armed = false;
        expect(allocation_probe::count == 0 && stable_reads == 10000 && cache.publications() == 1,
            "PU-73: stationary pool/queue hover borrows long text without allocation or republication");

        cache.clear();
        std::size_t entry_visits{};
        allocation_probe::count = 0;
        allocation_probe::armed = true;
        for (std::size_t frame = 0; frame < 10000; ++frame) {
            cache.invalidate_unless([&](const ui::ProductionHover&) { ++entry_visits; return false; });
            cache.clear();
        }
        allocation_probe::armed = false;
        expect(!cache.get() && entry_visits == 0 && allocation_probe::count == 0 && cache.publications() == 2,
            "PU-73: no-hover publication never visits pool/queue entries, allocates or republishes");

        cache.publish(7, long_type, queue);
        cache.publish(7, replacement_type, queue);
        expect(cache.get() && cache.get()->type == replacement_type && cache.publications() == 4,
            "PU-73: changed type under the same slot publishes exactly once");
        cache.invalidate_unless([](const ui::ProductionHover&) { return false; });
        expect(!cache.get() && cache.publications() == 5,
            "PU-73: removed/replaced publication invalidates retained hover once");
    }
}

void test_texts() {
    expect(ui::credits_text(Fixed::from_raw(credits(6050).raw() - 1)) == "6049", "PU-07: rounded down");
    expect(ui::credits_text(credits(6000)) == "6000", "PU-07: whole credits");
    expect(ui::population_text(1, 25) == "1/25", "PU-65: used over cap");
}

void test_pool_notifications() {
    tactical::PlayerEconomy ledger;
    tactical::EconomyPlayer player;
    ledger.queues[0] = {{x_wing, 1, credits(500), 1, 1}, {x_wing, 1, credits(500), 1, 0}};
    const auto service = [&](const std::uint64_t frame) {
        tactical::service_production(ledger, player, frame,
            [](const auto&) { return true; }, [](const auto&) { return tactical::BuildKind::unit; });
    };
    service(1);
    expect(ledger.pool_version == 1 && ledger.pool_additions == 1 && ledger.pool_addition_frame == 1,
           "PU-71: completion records an authoritative addition");
    ledger.pool.clear(); // consumed before the next presented snapshot
    service(2);
    tactical::EconomyView view;
    view.pool = ledger.pool;
    view.pool_version = ledger.pool_version;
    view.pool_additions = ledger.pool_additions;
    view.pool_addition_frame = ledger.pool_addition_frame;
    ui::PoolNotifications notification;
    notification.observe(view);
    expect(notification.additions == 2 && notification.frame == 3,
           "PU-71: skipped completion and deployment still notify, including duplicate types");
    service(3);
    expect(ledger.pool_additions == 2, "PU-71: idle production never notifies");
}

void test_warmed_menu_allocations() {
    auto gated_menu = menu();
    gated_menu.options[0].available = false;
    gated_menu.options[0].disabled_reason = std::string(256, 'x');
    auto buttons = ui::layout_build_buttons(gated_menu, credits(6000), {0, 0}, 5, 24);
    ui::BuildMenuCache cache;
    std::size_t card_builds{};
    const auto sync = [&] {
        if (!cache.refresh(buttons)) return;
        ++card_builds;
        // Card construction owns long type names and reasons; it must run only
        // on a menu change, just as the viewer's production card sync does.
        std::vector<std::string> card_strings;
        for (const auto& button : buttons) {
            card_strings.push_back(std::string(128, 'n'));
            card_strings.push_back(button.disabled_reason);
        }
    };
    sync();
    ui::AbilityButton ability;
    static constexpr std::string_view ability_reason = "This authored ability is unavailable until its tactical behavior is supported.";
    allocation_probe::count = 0;
    allocation_probe::armed = true;
    for (std::size_t frame = 0; frame < 10000; ++frame) {
        ability.disabled_reason = ability_reason;
        ui::update_build_buttons(buttons, gated_menu, credits(6000), {0, 0}, 5, 24);
        sync();
    }
    allocation_probe::armed = false;
    expect(ability.disabled_reason.data() == ability_reason.data(), "RG-03: ability reasons borrow immutable policy storage");
    expect(allocation_probe::count == 0 && card_builds == 1,
        "RG-04: unchanged open build menu allocates zero and constructs no cards");
    ui::update_build_buttons(buttons, gated_menu, credits(100), {0, 0}, 5, 24);
    expect(buttons[1].state == ui::BuildButtonState::unaffordable, "cached menu becomes unaffordable");
    ui::update_build_buttons(buttons, gated_menu, credits(6000), {5, 0}, 5, 24);
    expect(buttons[1].state == ui::BuildButtonState::queue_full, "cached menu becomes queue full");
    ui::update_build_buttons(buttons, gated_menu, credits(6000), {0, 0}, 5, 24);
    expect(buttons[1].enabled && buttons[1].state == ui::BuildButtonState::normal,
        "cached menu recovers its normal state");
    buttons[0].disabled_reason[0] = 'y';
    sync();
    expect(cache.buttons[0].disabled_reason == buttons[0].disabled_reason && card_builds == 2,
        "RG-04: a reason change rebuilds the owning tooltip once");
    buttons[1].enabled = false;
    sync();
    buttons[1].room = false;
    sync();
    buttons[1].price = 900;
    sync();
    buttons.pop_back();
    sync();
    expect(card_builds == 6, "menu state, price and size changes each rebuild once");
    cache.close();
    sync();
    expect(card_builds == 7, "reopening the same menu restores cards after selection mode");
    ui::BuildMenuCache empty;
    expect(empty.refresh({}) && !empty.refresh({}), "empty menus initialize once");
}

void test_warmed_pool_allocations() {
    tactical::EconomyView view;
    view.pool.assign(4096, x_wing);
    view.population_cap = 25;
    view.pool_additions = 4096;
    view.pool_addition_frame = 80;
    ui::PoolNotifications notification;
    ui::PoolLayoutCache cache;
    std::size_t visits{};
    const std::function<std::uint32_t(tactical::TypeId)> population_of = [](auto) { return 1U; };
    const auto update = [&] {
        notification.observe(view);
        if (cache.refresh(view)) {
            visits += view.pool.size();
            return ui::layout_pool(view.pool, view.population, view.population_cap, population_of);
        }
        return std::vector<ui::PoolSlot>{};
    };
    static_cast<void>(update());
    const auto warmed_visits = visits;
    allocation_probe::count = 0;
    allocation_probe::armed = true;
    for (std::size_t frame = 0; frame < 10000; ++frame) static_cast<void>(update());
    allocation_probe::armed = false;
    expect(allocation_probe::count == 0, "HUD: 10000 warmed nonempty-pool frames allocate zero");
    expect(visits == warmed_visits && cache.rebuilds == 1, "HUD: unchanged pool is never scanned again");
    expect(notification.additions == 4096 && notification.frame == 81, "HUD: unchanged notification phase stays fixed in completed ticks");
    ++view.pool_version;
    static_cast<void>(update());
    ++view.population;
    static_cast<void>(update());
    ++view.population_cap;
    static_cast<void>(update());
    expect(cache.rebuilds == 4, "HUD: pool, population and cap changes each invalidate once");
}

void test_warmed_pad_allocations() {
    auto pad_menu = menu();
    pad_menu.options.resize(ui::pad_slot_count, pad_menu.options.front());
    pad_menu.options[1].disabled_reason = std::string(256, 'g');
    pad_menu.options[1].available = false;
    std::vector<ui::BuildButton> buttons;
    const std::array<std::uint32_t, ui::pad_slot_count> rows{};
    ui::update_pad_buttons(buttons, pad_menu, credits(6000), 0, 0, 24, rows);
    const auto* storage = buttons.data();
    ui::BuildMenuCache cache;
    std::size_t metadata_builds{};
    const auto sync = [&] {
        if (!cache.refresh(buttons) || !cache.layout_changed) return;
        ++metadata_builds;
        std::vector<std::string> names;
        for (const auto& button : buttons) {
            names.push_back(std::string(128, 'n'));
            names.push_back(button.disabled_reason);
        }
    };
    sync();
    allocation_probe::count = 0;
    allocation_probe::armed = true;
    for (std::uint64_t frame = 0; frame < 10000; ++frame) {
        ui::update_pad_buttons(buttons, pad_menu, credits(6000), frame, 0, 24, rows);
        sync();
    }
    allocation_probe::armed = false;
    expect(allocation_probe::count == 0 && buttons.data() == storage && metadata_builds == 1
               && cache.layout_rebuilds == 1 && cache.state_updates == 0,
           "WBP-36: 10000 unchanged pad snapshots retain six-button storage and allocate zero");
    allocation_probe::count = 0;
    allocation_probe::armed = true;
    for (std::uint64_t frame = 0; frame < 10000; ++frame) {
        ui::update_pad_buttons(buttons, pad_menu, credits(6000), frame, 10000, 24, rows);
        sync();
    }
    allocation_probe::armed = false;
    expect(allocation_probe::count == 0 && buttons.data() == storage && metadata_builds == 1
               && cache.layout_rebuilds == 1 && cache.state_updates == 10000 && !buttons[0].enabled
               && buttons[0].cooldown_progress == 0.9999,
           "WBP-36: advancing recharge updates six buttons in place without allocation");
    ui::update_pad_buttons(buttons, pad_menu, credits(100), 10000, 10000, 24, rows);
    sync();
    expect(buttons[0].state == ui::BuildButtonState::unaffordable && !buttons[0].enabled,
           "WBP-36: retained pad buttons become unaffordable after recharge");
    ui::update_pad_buttons(buttons, pad_menu, credits(6000), 10000, 10000, 24, rows);
    sync();
    expect(buttons[0].state == ui::BuildButtonState::normal && buttons[0].enabled,
           "WBP-36: retained pad buttons recover their normal state");
    pad_menu.options[0].available = false;
    ui::update_pad_buttons(buttons, pad_menu, credits(6000), 10000, 10000, 24, rows);
    sync();
    expect(!buttons[0].enabled && metadata_builds == 1, "WBP-36: availability updates state without rebuilding names");
    pad_menu.options[0].type = y_wing;
    ui::update_pad_buttons(buttons, pad_menu, credits(6000), 10000, 10000, 24, rows);
    sync();
    expect(metadata_builds == 2 && cache.layout_rebuilds == 2, "WBP-36: a changed menu type rebuilds metadata once");
    cache.close();
    sync();
    expect(metadata_builds == 3, "WBP-36: reopening restores the retained menu once after ordinary selection");
}

void test_pad_station_transitions() {
    auto shared_menu = menu();
    std::vector<ui::BuildButton> buttons;
    ui::BuildMenuCache cache;
    ui::update_pad_buttons(buttons, shared_menu, credits(6000), 50, 100);
    expect(cache.refresh(buttons) && buttons[0].pad && buttons[0].cooldown_progress == 0.5,
           "WBP-36: transition starts with a cooling pad palette");
    ui::update_build_buttons(buttons, shared_menu, credits(6000), {0, 0}, 5, 24);
    expect(cache.refresh(buttons) && cache.layout_changed
               && std::all_of(buttons.begin(), buttons.end(), [](const auto& button) {
                   return !button.pad && button.cooldown_progress == 1.0;
               }), "WBP-36/PU-61: normal producer clears every retained pad tint, tooltip and dial flag");
    shared_menu.options[0].build_frames = 900;
    ui::update_build_buttons(buttons, shared_menu, credits(6000), {0, 0}, 5, 24);
    expect(cache.refresh(buttons) && !cache.layout_changed && buttons[0].build_frames == 900,
           "WPR-50: changed build duration refreshes the cached tooltip without rebuilding layout");
    shared_menu.options[0].build_frames = 450;
    ui::update_pad_buttons(buttons, shared_menu, credits(6000), 75, 100);
    expect(cache.refresh(buttons) && cache.layout_changed && buttons[0].pad
               && buttons[0].build_frames == 450
               && !buttons[0].enabled && buttons[0].cooldown_progress == 0.75,
           "WBP-36: returning to a pad restores its own cooldown state");
}

void test_capture_colorization() {
    constexpr std::array<std::uint8_t, 3> grey{100, 100, 100};
    constexpr std::array<std::uint8_t, 3> blue{0, 128, 255};
    constexpr std::array<std::uint8_t, 3> red{255, 0, 0};
    // #9390 (debug build capture service): the colour is the old owner's moving to the new owner's by the transition.
    const auto neutral = ui::capture_colour(0.0, grey, blue);
    const auto claiming = ui::capture_colour(0.5, grey, blue);
    const auto captured = ui::capture_colour(0.0, blue, blue);
    const auto neutralizing = ui::capture_colour(0.5, blue, grey);
    const auto recapturing = ui::capture_colour(1.0, blue, red);
    const auto near = [](const float value, const double expected) { return std::abs(value - expected) < 1e-6; };
    expect(near(neutral[0], 100.0 / 255.0) && near(neutral[2], 100.0 / 255.0),
        "#9390: a neutral point at rest shows the neutral faction's colour, not white");
    expect(near(claiming[0], 50.0 / 255.0) && near(claiming[2], 177.5 / 255.0),
        "#9390: half a capture is halfway from the neutral colour to the claimer's");
    expect(near(captured[0], 0.0) && near(captured[1], 128.0 / 255.0) && near(captured[2], 1.0),
        "#9390: a captured point shows its owner's colour");
    expect(neutralizing == claiming, "#9390: neutralization runs the same colours back");
    expect(near(recapturing[0], 1.0) && near(recapturing[1], 0.0) && near(recapturing[2], 0.0), "#9390: a finished transition shows the new owner's colour");
    allocation_probe::count = 0;
    allocation_probe::armed = true;
    for (std::size_t frame = 0; frame < 10000; ++frame) {
        const auto colour = ui::capture_colour(static_cast<double>(frame) / 10000.0, grey, blue);
        if (colour[2] < 100.0F / 255.0F) std::abort();
    }
    allocation_probe::armed = false;
    expect(allocation_probe::count == 0, "WBP-52: advancing capture colour allocates zero");
}

} // namespace

void test_land_refusal_labels() {
    using sim::tactical::RejectReason;
    // #7190: the pane names the simulation's own reason for a refused land drop; reasons a drop never raises name nothing.
    expect(ui::reinforcement_refusal_label(RejectReason::invalid_position) == "Cannot land there", "a point outside the legal ground has a label");
    expect(ui::reinforcement_refusal_label(RejectReason::no_population_room) == "No room for this company", "a full cap has a label");
    expect(ui::reinforcement_refusal_label(RejectReason::not_in_pool) == "Company not available", "an empty pool entry has a label");
    expect(ui::reinforcement_refusal_label(RejectReason::cannot_produce) == "Company cannot be called down", "a company the land cannot bind has a label");
    expect(ui::reinforcement_refusal_label(RejectReason::battle_decided) == "The battle is decided", "a decided battle has a label");
    expect(ui::reinforcement_refusal_label(RejectReason::none).empty() && ui::reinforcement_refusal_label(RejectReason::insufficient_credits).empty(),
        "no refusal and unrelated reasons name nothing");
}

int main() {
    ui::PadPalette palette;
    expect(!palette.open(42, false) && !palette.entity(), "WBP-08: proximity/fog/alliance gate opening");
    const auto options = ui::layout_pad_buttons(menu(), credits(6000), 0, 0);
    expect(palette.open(42, true), "WBP-08: eligible empty allied pad opens");
    const auto build = palette.click(0, options);
    expect(build && build->first == 42 && build->second == x_wing && !palette.entity(),
        "WBP-36: build names the pad and UC type, then closes");
    palette.open(42, true);
    expect(!palette.click(2, options) && !palette.entity(), "WBP-36: a disabled click also closes");
    expect(ui::pad_pick_target(42, true, 43, 44) == 43 && ui::pad_pick_target(42, true, 0, 44) == 44
        && ui::pad_pick_target(42, false, 43, 44) == 42, "WBP-35: hidden-child pick substitution");
    expect(ui::capture_fill(0.25, true) == 0.75 && ui::capture_fill(0.25, false) == 0.25,
        "WBP-37: neutralization reverses owner fill");
    // #9390: debug build hologram fill: the transition, 1 minus it when the owner the service moves toward is neutral,
    // and the end value after it (0 owned, 1 neutral).
    expect(ui::capture_hologram_fill(0.25, false) == 0.25 && ui::capture_hologram_fill(0.25, true) == 0.75
        && ui::capture_hologram_fill(0.0, false) == 0.0 && ui::capture_hologram_fill(0.0, true) == 1.0,
        "#9390: the capture hologram fill follows the transition and ends at 0 owned, 1 neutral");
    // WBP-55: rest, claim by 2, held while contested, taken; then neutralised (the old owner's variant).
    constexpr std::uint32_t neutral = 0;
    ui::CapturePointClip clip;
    const auto step = [&](std::uint32_t owner, std::uint32_t target, double progress) {
        ui::update_capture_point_clip(clip, owner, target, neutral, progress);
        return std::pair{clip.transition, clip.faction_of};
    };
    expect(step(neutral, neutral, 0.0) == std::pair{false, neutral} && step(neutral, 2, 0.1) == std::pair{true, 2U}
        && step(neutral, 3, 0.2) == std::pair{true, 2U} && step(2, 2, 0.0) == std::pair{false, 2U}
        && step(2, neutral, 0.1) == std::pair{true, 2U} && step(neutral, 3, 0.1) == std::pair{true, 3U}
        && step(neutral, 3, 0.0) == std::pair{false, neutral},
        "WBP-55: a capture point's clip follows its owner and the faction taking it");
    expect(ui::pad_time_progress(50, 0, 100) == 0.5 && ui::construction_alternate(0.1, 3) == 3
        && ui::construction_alternate(0.8, 3) == 1, "WBP-17/37: hull regression is separate from elapsed time");
    const std::vector<ui::DamageStage> stages{{1.0, 0}, {0.66, 1}, {0.33, 2}, {0.0, 3}};
    expect(ui::damage_alternate(stages, 1.0) == 0U && ui::damage_alternate(stages, 0.67) == 0U
        && ui::damage_alternate(stages, 0.66) == 1U && ui::damage_alternate(stages, 0.34) == 1U
        && ui::damage_alternate(stages, 0.33) == 2U && ui::damage_alternate(stages, 0.01) == 2U
        && ui::damage_alternate(stages, 0.0) == 3U, "WBS-03: the last threshold at or above the health picks the alternate");
    const std::vector<ui::DamageStage> empty_pad{{1.0, 3}};
    expect(ui::damage_alternate(empty_pad, 1.0) == 3U && ui::damage_alternate(empty_pad, 0.5) == 3U,
        "WBS-04: an empty pad shows its destroyed alternate at full health");
    expect(ui::admitted_alternate(2U, 2U) == 2U && ui::admitted_alternate(0U, 0U) == 0U,
        "WBS-03: a stage the model has a part for is shown");
    expect(!ui::admitted_alternate(3U, 2U) && !ui::admitted_alternate(1U, std::nullopt) && !ui::admitted_alternate(std::nullopt, 3U),
        "WBS-03: a stage past the model's highest, or any stage of a model without one, changes nothing");
    expect(!ui::damage_alternate(std::vector<ui::DamageStage>{}, 0.1), "WBS-02: a type without damage stages keeps its alternate");
    expect(!ui::alternate_effect_held(true, true, false, false) && ui::alternate_effect_held(true, true, false, true),
        "WBS-07: a marked effect shows when damage raises the alternate, not when repair lowers it");
    expect(ui::alternate_effect_held(true, true, true, false) && ui::alternate_effect_held(true, false, true, false),
        "WBS-07: a construction child never shows a marked effect");
    expect(!ui::alternate_effect_held(false, true, true, true) && !ui::alternate_effect_held(true, false, false, true),
        "WBS-07: unmarked effects and a finished building's untagged effects are not held");
    const auto pad = ui::layout_pad_buttons(menu(), credits(550), 100, 100);
    expect(pad.size() == 3 && pad[0].pad && pad[0].enabled && pad[1].enabled && !pad[2].enabled,
        "WBP-36: UC menu availability and exact affordable boundary");
    const auto cooling = ui::layout_pad_buttons(menu(), credits(6000), 99, 100);
    expect(!cooling[0].enabled && cooling[0].cooldown_progress == 0.99,
        "WBP-36: cooldown disables independently of queue room");
    const std::array<std::uint32_t, 3> rows{0, 0, 1};
    const auto authored = ui::layout_pad_buttons(menu(), credits(6000), 50, 100, 24, rows);
    expect(authored[0].slot == 0 && authored[1].slot == 2 && authored[2].slot == 5,
        "WBP-36: GUI_Row maps options to authored card columns");
    auto large_menu = menu();
    large_menu.options.resize(10, large_menu.options.front());
    expect(ui::layout_pad_buttons(large_menu, credits(6000), 0, 0, 24).size() == 6,
        "WBP-36: a pad exposes at most six authored card slots");
    test_station_affiliation();
    test_buttons();
    test_menu_limits();
    test_land_research();
    test_queue();
    test_pool();
    test_pending_drop_retry();
    test_land_drop_population();
    test_land_population_ceiling();
    test_campaign_pool();
    test_texts();
    test_retained_hover_work();
    test_pool_notifications();
    test_warmed_pool_allocations();
    test_warmed_pad_allocations();
    test_pad_station_transitions();
    test_capture_colorization();
    test_warmed_menu_allocations();
    test_land_refusal_labels();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " production check(s) failed\n";
        return 1;
    }
    std::cout << "production: all checks passed\n";
    return 0;
}
