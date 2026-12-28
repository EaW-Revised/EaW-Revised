// #454: the command bar's ability buttons (docs/behaviour/foc-ability-buttons.md). Which buttons a card
// layout shows, their icon, disabled state, recharge dial and autofire mark, the card marks, what a
// click requests and the default hotkeys. The Godot half (drawing, the pointer) runs in the viewer
// (tests/presentation/renderer/test_tactical_hud.py and test_battle_input.py).

#include "eawr/presentation/ui/ability_buttons.hpp"
#include "eawr/presentation/ui/key_map.hpp"
#include "eawr/presentation/ui/land_spread.hpp"
#include "ui_test_support.hpp"

#include <algorithm>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {
using namespace eawr;
namespace ui = presentation::ui;
using test::ui::expect;

constexpr std::uint32_t defend = 1;
constexpr std::uint32_t hunt = 6;
constexpr std::uint32_t turbo = 9;
constexpr std::uint32_t power_to_weapons = 29;
constexpr std::uint32_t ion_cannon_shot = 41;
constexpr std::uint32_t spoiler_lock = 43;

ui::CardUnit unit(const sim::EntityId id, std::string type, const std::uint32_t ability,
                  const std::uint32_t second = ui::ability_none) {
    ui::CardUnit result;
    result.id = id;
    result.members = {id};
    result.type = std::move(type);
    result.ability = ability;
    result.second_ability = second;
    return result;
}

// The M2 Rebel start box-selected (docs/behaviour/foc-unit-cards.md K-1) plus an Acclamator-like
// type with two abilities.
std::vector<ui::CardUnit> start() {
    return {unit(1, "Nebulon_B_Frigate", defend), unit(2, "Corellian_Corvette", turbo),
            unit(3, "Y-Wing_Squadron", ion_cannon_shot), unit(4, "X-Wing_Squadron", spoiler_lock),
            unit(5, "X-Wing_Squadron", spoiler_lock)};
}

[[nodiscard]] const ui::AbilityButton* find(const ui::AbilityBar& bar, const std::uint32_t ability) {
    for (const ui::AbilityButton& button : bar.buttons) {
        if (button.ability == ability) return &button;
    }
    return nullptr;
}

// CBA-01, CBA-02, CBA-04, CBA-05, CBA-06.
void test_buttons() {
    const std::vector<ui::CardUnit> units = start();
    const ui::CardLayout layout = ui::layout_unit_cards(units, 24);
    ui::ReadyAbilities state;
    state.set_units(units);
    const ui::AbilityBar bar = ui::ability_bar(layout, units, state, nullptr);
    expect(bar.buttons.size() == 4, "one button per ability group");
    const ui::AbilityButton* shield = find(bar, defend);
    const ui::AbilityButton* foils = find(bar, spoiler_lock);
    expect(shield != nullptr && shield->component == 0 && shield->icon == "i_sa_defend_mode.tga" && !shield->shifted,
           "CBA-01: a one-column group at column 0 takes special_button_00 with the engine icon");
    expect(foils != nullptr && foils->component == 6 && foils->units.size() == 2, "the X-wing group's column 3 gives 3 + 3");
    expect(find(bar, ion_cannon_shot) != nullptr && find(bar, ion_cannon_shot)->icon == "i_sa_ion_cannon_shot.tga",
           "CBA-04: ION_CANNON_SHOT's icon");
    expect(shield != nullptr && !shield->disabled && shield->recharge == 1.0 && !shield->autofire,
           "a ready group: enabled, no dial, no autofire mark");
    expect(bar.marks.empty(), "ready units put no marks on their cards");

    state.stage({{4, spoiler_lock, {ui::AbilityStatus::recharging, 0.25, true}},
                 {5, spoiler_lock, {ui::AbilityStatus::recharging, 0.5, true}},
                 {1, defend, {ui::AbilityStatus::disabled, 1.0, false}},
                 {2, turbo, {ui::AbilityStatus::active, 1.0, false}}});
    const ui::AbilityBar staged = ui::ability_bar(layout, units, state, nullptr);
    foils = find(staged, spoiler_lock);
    expect(foils != nullptr && foils->recharge == 0.5 && foils->autofire, "CBA-05, CBA-06: the largest completion, all on autofire");
    expect(find(staged, defend) != nullptr && find(staged, defend)->disabled, "CBA-02: every unit disabled disables the button");
    const auto mark = [&](const std::size_t slot) -> const ui::CardAbilityMark* {
        for (const ui::CardAbilityMark& candidate : staged.marks) {
            if (candidate.slot == slot) return &candidate;
        }
        return nullptr;
    };
    const ui::UnitCard* corvette = nullptr;
    for (const ui::UnitCard& card : layout.cards) {
        if (card.unit == 1) corvette = &card;
    }
    expect(corvette != nullptr && mark(corvette->slot) != nullptr && mark(corvette->slot)->icon == "i_sa_power_to_engines.tga"
               && !mark(corvette->slot)->dial,
           "CBA-08: an active unit's card shows its ability icon");
    std::size_t recharging = 0;
    for (const ui::CardAbilityMark& candidate : staged.marks) {
        if (candidate.dial && candidate.autofire && !candidate.icon.empty()) ++recharging;
    }
    expect(recharging == 2, "CBA-08: recharging cards show the icon, their dial and the autofire box");

    // CBA-02: a unit without state for the ability hides its group's button.
    ui::ReadyAbilities partial;
    std::vector<ui::CardUnit> known = units;
    known.pop_back();
    partial.set_units(known);
    const ui::AbilityBar hidden = ui::ability_bar(layout, units, partial, nullptr);
    expect(find(hidden, spoiler_lock) == nullptr && hidden.buttons.size() == 3, "CBA-02: a unit without state hides the button");
}

// CBA-08 (#521): every M2 roster ability's card mark resolves a real icon in each state that draws
// one (active, recharging, and ready on autofire), never the bare autofire box the sheet-states eye
// check caught on the X-wing's SPOILER_LOCK.
void test_m2_roster_marks_resolve_icons() {
    constexpr std::array<std::uint32_t, 6> roster{defend, hunt, turbo, power_to_weapons, ion_cannon_shot, spoiler_lock};
    const std::array<ui::UnitAbilityState, 4> states{{{ui::AbilityStatus::active, 1.0, false},
                                                     {ui::AbilityStatus::active, 1.0, true},
                                                     {ui::AbilityStatus::recharging, 0.4, false},
                                                     {ui::AbilityStatus::ready, 1.0, true}}};
    for (const std::uint32_t ability : roster) {
        for (const ui::UnitAbilityState& drawn : states) {
            const std::vector<ui::CardUnit> units{unit(1, "Roster_Unit", ability)};
            const ui::CardLayout layout = ui::layout_unit_cards(units, 24);
            ui::ReadyAbilities state;
            state.set_units(units);
            state.stage({{1, ability, drawn}});
            const ui::AbilityBar bar = ui::ability_bar(layout, units, state, nullptr);
            const std::string message =
                "CBA-08: " + std::string(ui::ability_name(ability)) + "'s card mark shows a real icon, not a bare box";
            expect(bar.marks.size() == 1 && !bar.marks.front().icon.empty(), message.c_str());
        }
    }
    // A ready ability with autofire off draws nothing on its card.
    const std::vector<ui::CardUnit> units{unit(1, "Roster_Unit", spoiler_lock)};
    ui::ReadyAbilities idle;
    idle.set_units(units);
    idle.stage({{1, spoiler_lock, {ui::AbilityStatus::ready, 1.0, false}}});
    expect(ui::ability_bar(ui::layout_unit_cards(units, 24), units, idle, nullptr).marks.empty(),
           "CBA-08: a ready ability off autofire draws no card mark");
}

// CBA-05, CBA-08: a timed ability that is on draws its dial (the share of the duration left) on the
// button and the card; an untimed one does not.
void test_active_dial() {
    const std::vector<ui::CardUnit> units{unit(1, "Corvette", turbo), unit(2, "X-wing", spoiler_lock)};
    const ui::CardLayout layout = ui::layout_unit_cards(units, 24);
    ui::ReadyAbilities state;
    state.set_units(units);
    state.stage({{1, turbo, {ui::AbilityStatus::active, 0.4, false}}, {2, spoiler_lock, {ui::AbilityStatus::active, 1.0, false}}});
    const ui::AbilityBar bar = ui::ability_bar(layout, units, state, nullptr);
    const ui::AbilityButton* timed = find(bar, turbo);
    const ui::AbilityButton* untimed = find(bar, spoiler_lock);
    expect(timed != nullptr && timed->recharge == 0.4, "CBA-05: an active timed ability's button draws its dial");
    expect(untimed != nullptr && untimed->recharge == 1.0, "CBA-05: an active untimed ability's button draws no dial");
    std::size_t dials = 0;
    for (const ui::CardAbilityMark& mark : bar.marks) {
        if (mark.dial && *mark.dial == 0.4 && !mark.icon.empty()) ++dials;
        if (!mark.dial) expect(!mark.icon.empty(), "CBA-08: the untimed active card shows its icon and no dial");
    }
    expect(dials == 1 && bar.marks.size() == 2, "CBA-08: the timed active card shows its icon and its dial");

    // CBA-05: zero completion is still a dial, both on the last active frame and
    // at the start of recharge. It must not become the ready-state sentinel.
    for (const ui::AbilityStatus status : {ui::AbilityStatus::active, ui::AbilityStatus::recharging}) {
        state.stage({{1, turbo, {status, 0.0, false}}});
        const ui::AbilityBar boundary = ui::ability_bar(layout, units, state, nullptr);
        const ui::AbilityButton* zero = find(boundary, turbo);
        expect(zero != nullptr && zero->recharge == 0.0, "CBA-05: zero completion keeps the button dial");
        bool card_dial = false;
        for (const ui::CardAbilityMark& mark : boundary.marks) {
            if (mark.icon == "i_sa_power_to_engines.tga" && mark.dial && *mark.dial == 0.0) card_dial = true;
        }
        expect(card_dial, "CBA-08: zero completion keeps the card dial");
    }
}

// CBA-01: a second ability shifts both buttons and takes the next component.
void test_second_ability() {
    const std::vector<ui::CardUnit> units{unit(7, "Acclamator", power_to_weapons, turbo), unit(8, "Acclamator", power_to_weapons, turbo)};
    const ui::CardLayout layout = ui::layout_unit_cards(units, 24);
    ui::ReadyAbilities state;
    state.set_units(units);
    const ui::AbilityBar bar = ui::ability_bar(layout, units, state, [](const ui::CardUnit&, const bool second) {
        return std::string_view(second ? "custom_second.tga" : "");
    });
    expect(bar.buttons.size() == 2, "two buttons for a group with a second ability");
    if (bar.buttons.size() != 2) return;
    expect(bar.buttons[0].component == 0 && bar.buttons[1].component == 1 && bar.buttons[0].shifted && bar.buttons[1].shifted
               && bar.buttons[1].second,
           "the second ability takes the next component; both shift left");
    expect(bar.buttons[0].icon == "i_sa_power_to_weapons.tga" && bar.buttons[1].icon == "custom_second.tga",
           "CBA-04: Alternate_Icon_Name wins over the engine table");
}

void test_shared_icon_order() {
    std::vector<ui::CardUnit> units{unit(7, "Alpha", power_to_weapons), unit(8, "Beta", power_to_weapons)};
    ui::ReadyAbilities state;
    state.set_units(units);
    state.stage({{7, power_to_weapons, {ui::AbilityStatus::active, 1.0, false}},
                 {8, power_to_weapons, {ui::AbilityStatus::active, 1.0, false}}});
    const auto icon = [](const ui::CardUnit& value, bool) -> std::string_view { return value.type; };
    const auto run = [&] { return ui::ability_bar(ui::layout_unit_cards(units, 24), units, state, icon); };
    const auto first = run();
    std::reverse(units.begin(), units.end());
    const auto reversed = run();
    expect(first.buttons.size() == 1 && reversed.buttons.size() == 1
        && first.buttons[0].icon == "Beta" && reversed.buttons[0].icon == "Beta",
        "CBA-04: shared button uses stable last unit regardless of card order");
    state.stage({{8, power_to_weapons, {ui::AbilityStatus::active, 1.0, false}}});
    const auto ready = run();
    expect(ready.buttons.size() == 1 && ready.buttons[0].icon == "Alpha",
        "CBA-04: the first ready unit supplies the shared button icon");
}

// CBA-09.
void test_clicks() {
    const std::vector<ui::CardUnit> units = start();
    const ui::CardLayout layout = ui::layout_unit_cards(units, 24);
    ui::ReadyAbilities state;
    state.set_units(units);
    const ui::AbilityBar bar = ui::ability_bar(layout, units, state, nullptr);
    const auto shield = ui::ability_click(*find(bar, defend), false, state);
    expect(shield && shield->kind == ui::AbilityRequest::Kind::activate && !shield->targeted && shield->units == std::vector<sim::EntityId>{1},
           "a ready group activates");
    const auto ion = ui::ability_click(*find(bar, ion_cannon_shot), false, state);
    expect(ion && ion->targeted, "ION_CANNON_SHOT takes a target first");
    const auto autofire = ui::ability_click(*find(bar, spoiler_lock), true, state);
    expect(autofire && autofire->kind == ui::AbilityRequest::Kind::autofire_on && autofire->units.size() == 2,
           "a right click turns autofire on");
    state.stage({{4, spoiler_lock, {ui::AbilityStatus::active, 1.0, true}}, {5, spoiler_lock, {ui::AbilityStatus::active, 1.0, true}},
                 {2, turbo, {ui::AbilityStatus::recharging, 0.3, false}}});
    const ui::AbilityBar staged = ui::ability_bar(layout, units, state, nullptr);
    const auto off = ui::ability_click(*find(staged, spoiler_lock), false, state);
    expect(off && off->kind == ui::AbilityRequest::Kind::deactivate, "every unit active: the click switches it off");
    const auto autofire_off = ui::ability_click(*find(staged, spoiler_lock), true, state);
    expect(autofire_off && autofire_off->kind == ui::AbilityRequest::Kind::autofire_off, "every unit on autofire: off");
    expect(!ui::ability_click(*find(staged, turbo), false, state), "nothing ready: no request");
}

// CBA-10, #9031: the ability keys come from the key map.
std::optional<std::uint32_t> hotkey(const ui::PlayerSettings& settings, const std::string_view chord) {
    const auto parsed = ui::parse_key_chord(chord);
    return parsed ? ui::ability_hotkey(settings, *parsed) : std::nullopt;
}

void test_hotkeys() {
    const ui::PlayerSettings defaults;
    expect(hotkey(defaults, "Shift+O") == defend, "Shift+O: DEFEND");
    expect(hotkey(defaults, "Shift+E") == turbo, "Shift+E: TURBO");
    expect(hotkey(defaults, "Shift+W") == spoiler_lock, "Shift+W: SPOILER_LOCK");
    expect(hotkey(defaults, "Shift+I") == ion_cannon_shot, "Shift+I: ION_CANNON_SHOT");
    expect(hotkey(defaults, "Ctrl+B") == power_to_weapons, "Ctrl+B: POWER_TO_WEAPONS");
    expect(hotkey(defaults, "Alt+]") == ui::ability_index("INVULNERABILITY"), "Alt+]: INVULNERABILITY");
    expect(!hotkey(defaults, "O") && !ui::ability_hotkey(defaults, {true, true, false, "O"}), "modifiers are exact");
    expect(!hotkey(defaults, "S"), "plain S stays the stop key");
    expect(!hotkey(defaults, "Alt+Z") && !hotkey(defaults, "Ctrl+U"), "KM-T5: rows without an CBA-10 ability press nothing");

    // A rebound ability answers on the new chord and not on the old one.
    ui::PlayerSettings rebound;
    rebound.keys["DEFEND"] = "Ctrl+Y";
    expect(hotkey(rebound, "Ctrl+Y") == defend, "rebound DEFEND answers on Ctrl+Y");
    expect(!hotkey(rebound, "Shift+O"), "rebound DEFEND no longer answers on Shift+O");
    expect(hotkey(rebound, "Shift+E") == turbo, "other abilities keep their defaults");
    rebound.keys["TRACTOR_BEAM"] = "F7";
    expect(hotkey(rebound, "F7") == ui::ability_index("TRACTOR_BEAM") && !hotkey(rebound, "Shift+T"), "a named key works too");

    // KM-B2: an unbound ability answers to nothing, not to its default.
    ui::PlayerSettings cleared;
    cleared.keys["DEFEND"] = std::string(ui::unbound_key_text);
    expect(!hotkey(cleared, "Shift+O"), "unbound DEFEND does nothing");
    for (const auto& row : ui::key_map_commands())
        if (row.ab10 == "DEFEND") expect(!ui::effective_key(cleared, row), "unbound DEFEND has no key");

    // An override that is not a usable key chord falls back to the default (key_map.hpp effective_key).
    ui::PlayerSettings damaged;
    damaged.keys["DEFEND"] = "Ctrl+Shift+";
    expect(hotkey(damaged, "Shift+O") == defend, "a damaged override keeps the default");
}

void test_land_attacks() {
    namespace tactical = sim::tactical;
    using Kind = tactical::AbilityKind;
    const std::map<sim::EntityId, sim::EntityId> roots{{11, 10}, {12, 10}};
    const std::map<sim::EntityId, std::vector<sim::EntityId>> members{{10, {11, 12}}};
    const ui::LandAbilityCards cards{roots, members};
    for (const auto name : {"FORCE_TELEKINESIS", "FORCE_WHIRLWIND", "DRAIN_LIFE", "STUN", "FORCE_LIGHTNING", "FLAME_THROWER", "BERSERKER", "LURE", "AREA_EFFECT_STUN", "SABER_THROW", "INFECTION"}) {
        const auto button = ui::ability_index(name);
        const auto kind = ui::land_toggle_kind(button);
        expect(kind == tactical::land_ability_kind(name)
            && ui::ability_targeted(button) == (kind == Kind::force_telekinesis || kind == Kind::force_lightning
                || kind == Kind::flame_thrower || kind == Kind::berserker
                || kind == Kind::infection || kind == Kind::saber_throw), "attack button and targeting mode");
        std::map<sim::EntityId, tactical::TacticalInstance> live;
        for (const auto id : {10U, 11U, 12U}) {
            live[id].entity_id = id;
            live[id].type_id = id;
            live[id].owner = 1;
        }
        tactical::AbilityTable abilities;
        auto& profile = abilities.profiles.emplace_back();
        profile.type_id = 11;
        profile.abilities.emplace_back().kind = kind;
        auto& slot = live[11].abilities.emplace_back();
        slot.kind = kind;
        slot.ready = true;
        tactical::LandSessionContent land;
        const auto read = [&](sim::EntityId id) {
            return cards.attack_state(id, kind, [&](auto unit) { return &live.at(unit); },
                [](const auto&) { return true; }, land, abilities);
        };
        if (kind == Kind::lure) {
            // WLU-01: a LURE without pulse data (no listed type) still switches on.
            expect(read(10).status == ui::AbilityStatus::ready, "a Lure that lists no type is ready");
            auto& lure = profile.abilities.front().lure.emplace();
            lure.max_pulses = 1;
            lure.target_types = {12};
        } else {
            expect(read(10).status == ui::AbilityStatus::disabled, "unbound attack stays disabled");
            land.attacks[11].emplace_back().kind = kind;
        }
        expect(read(10).status == ui::AbilityStatus::ready && read(11).status == ui::AbilityStatus::ready
            && read(12).status == ui::AbilityStatus::disabled, "only the command root and carrier can cast");
        if (kind == Kind::lure) {
            slot.active = true;
            expect(read(10).status == ui::AbilityStatus::active && read(11).status == ui::AbilityStatus::active,
                "an active Lure can be switched off on the company or holder card");
            slot.active = false;
        }
        slot.ready = false;
        slot.remaining_frames = 3;
        slot.total_frames = 4;
        expect(read(10).status == ui::AbilityStatus::recharging && read(10).recharge == 0.25,
            "the attack card reads the physical carrier countdown");
    }
}

void test_land_hunt() {
    namespace tactical = sim::tactical;
    using Kind = tactical::AbilityKind;
    using Status = ui::AbilityStatus;
    expect(hotkey({}, "Shift+H") == hunt && !ui::ability_targeted(hunt), "CBA-10: Hunt is an untargeted button");
    ui::PlayerSettings rebound;
    rebound.keys["HUNT_ENEMIES"] = "F7";
    expect(hotkey(rebound, "F7") == hunt && !hotkey(rebound, "Shift+H"), "Hunt uses the rebound chord");
    expect(ui::land_toggle_kind(ui::ability_index("CAPTURE_VEHICLE")) == Kind::capture_vehicle
        && ui::ability_targeted(ui::ability_index("CAPTURE_VEHICLE"))
        && ui::land_toggle_kind(ui::ability_index("EJECT_VEHICLE_THIEF")) == Kind::eject_vehicle_thief
        && !ui::ability_targeted(ui::ability_index("EJECT_VEHICLE_THIEF")),
        "WLAB-33/34: capture takes an object and ejection is an immediate button");
    expect(ui::land_toggle_kind(hunt) == Kind::hunt && ui::land_toggle_kind(turbo) == Kind::none,
        "the live whitelist admits Hunt only with its own reader");

    std::map<sim::EntityId, sim::EntityId> roots{{11, 10}, {12, 10}, {13, 10}, {21, 20}};
    const std::map<sim::EntityId, std::vector<sim::EntityId>> members{{10, {12, 13, 11}}, {20, {21}}};
    const ui::LandAbilityCards cards{roots, members};
    std::map<sim::EntityId, tactical::TacticalInstance> live;
    tactical::AbilityTable abilities;
    tactical::AbilityStatus ready;
    ready.kind = Kind::hunt;
    ready.ready = true;
    auto active = ready;
    active.active = true;
    active.ready = false;
    auto other = ready;
    other.kind = Kind::spread_out;
    for (const sim::EntityId id : {10U, 11U, 12U, 20U, 21U}) {
        auto& body = live[id];
        body.entity_id = id;
        body.type_id = id;
        body.owner = 1;
        auto& profile = abilities.profiles.emplace_back();
        profile.type_id = body.type_id;
        profile.abilities.emplace_back().kind = other.kind;
        profile.abilities.emplace_back().kind = Kind::hunt;
        body.abilities = {other, id == 10 || id == 21 ? active : ready};
    }
    const auto lookup = [&](sim::EntityId id) {
        const auto row = live.find(id);
        return row == live.end() ? nullptr : &row->second;
    };
    ui::CommandScheduler scheduler(1);
    scheduler.present_snapshot(0);
    sim::EntityId denied{};
    const auto controlled = [&](const auto& body) {
        ui::TacticalIntent pending;
        pending.verb = ui::TacticalVerb::ability;
        pending.unit_ability = Kind::hunt;
        pending.units = {body.entity_id};
        return body.owner == 1 && body.entity_id != denied && !scheduler.consumed(pending);
    };
    bool locked = false;
    {
        tactical::LandSessionContent land;
        auto& slot = live.at(11).abilities.front();
        for (const auto kind : {Kind::force_confuse, Kind::cable_attack, Kind::area_effect_convert, Kind::tactical_bribe}) {
            slot.kind = kind;
            expect(cards.control_state(10, kind, lookup, controlled, land).status == Status::disabled,
                "a missing member binding keeps the control button disabled");
            if (kind == Kind::force_confuse) land.confusion[11] = {};
            if (kind == Kind::cable_attack) land.cables[11] = {};
            if (kind == Kind::area_effect_convert) land.conversion_blasts[11] = {};
            if (kind == Kind::tactical_bribe) land.bribes[11] = {};
            expect(cards.control_state(10, kind, lookup, controlled, land).status == Status::ready,
                "the member binding enables the company control button");
        }
        live.at(10).abilities.front().kind = Kind::targeted_hack;
        land.hacks[10].member = 14;
        expect(cards.control_state(10, Kind::targeted_hack, lookup, controlled, land).status == Status::disabled,
            "WLAB-67: the team needs its named hacker");
        land.hacks[10].member = 11;
        expect(cards.control_state(10, Kind::targeted_hack, lookup, controlled, land).status == Status::ready,
            "WLAB-67: the team switch is ready with its hacker");
        live.at(10).abilities.front() = other;
        slot.kind = Kind::capture_vehicle;
        expect(cards.control_state(10, Kind::capture_vehicle, lookup, controlled, land).status == Status::disabled,
            "WLAB-34: a button alone cannot confer the thief behaviour");
        land.vehicle_thieves[11] = {};
        expect(cards.control_state(10, Kind::capture_vehicle, lookup, controlled, land).status == Status::ready,
            "WLAB-34: the named thief makes the company action available");
        slot.kind = Kind::eject_vehicle_thief;
        slot.ready = false;
        slot.remaining_frames = 10;
        slot.total_frames = 20;
        expect(cards.control_state(10, Kind::eject_vehicle_thief, lookup, controlled, land).status == Status::recharging,
            "WLAB-33: the vehicle shows its eject lockout");
        slot.ready = true;
        expect(cards.control_state(10, Kind::eject_vehicle_thief, lookup, controlled, land).status == Status::ready,
            "WLAB-33: the vehicle can eject after the lockout");
        slot = other;
    }
    std::vector<sim::EntityId> physical{11, 12};
    const auto allowed = [&](sim::EntityId id, const auto& holders, bool cancelling) {
        return (cancelling || !locked) && (id == 10 ? holders == physical : holders == std::vector<sim::EntityId>{21});
    };
    const auto read = [&](sim::EntityId id) { return cards.member_state(Kind::hunt, id, lookup, controlled, allowed, abilities); };
    expect(read(10).status == Status::ready && read(12).status == Status::ready && read(13).status == Status::disabled,
        "grouped holders ignore wrapper mirror and casualties, a dead member card cannot command");
    expect(read(20).status == Status::active && read(21).status == Status::active,
        "an independent holder can cancel through either card despite activation readiness");
    denied = 20;
    expect(read(21).status == Status::disabled, "an independent member cannot bypass a denied root");
    denied = 12;
    expect(read(11).status == Status::disabled, "one denied holder blocks the group");
    denied = 0;
    live[12].owner = 2;
    expect(read(10).status == Status::disabled, "a captured member invalidates the old group");
    live[12].owner = 1;
    live[11].script_hidden = true;
    live[20].script_unselectable = true;
    expect(read(10).status == Status::disabled && read(21).status == Status::disabled, "hidden member and unselectable root");
    live[11].script_hidden = live[20].script_unselectable = false;
    roots[12] = 20;
    expect(read(10).status == Status::disabled, "reject a stale reverse mapping");
    roots[12] = 10;
    physical = {12};
    expect(read(10).status == Status::disabled, "the admitted roster must match every live Hunt holder");
    abilities.profiles[1].abilities.pop_back();
    live[11].abilities.pop_back();
    expect(read(10).status == Status::disabled, "a follower alone cannot start the leader service");
    auto casualty = live.extract(11);
    expect(read(10).status == Status::ready, "the first surviving holder can now lead");
    live.insert(std::move(casualty));
    abilities.profiles[1].abilities.emplace_back().kind = Kind::hunt;
    live[11].abilities.push_back(ready);
    physical = {11, 12};
    auto& second = live[12].abilities[1];
    second = active;
    expect(read(10).status == Status::disabled, "a partial activation cannot issue a second group order");
    second = ready;
    second.ready = false;
    second.remaining_frames = 1;
    second.total_frames = 4;
    expect(read(10) == ui::UnitAbilityState{Status::recharging, 0.75}, "a cooling group member delays Hunt");
    second = other;
    expect(read(10).status == Status::disabled, "published and bound kinds must agree");
    second = ready;
    abilities.profiles[2].abilities[1].expiration_frames = 10;
    expect(read(10).status == Status::disabled, "one timed slot must not strand an untimed group member");
    abilities.profiles[2].abilities[1].expiration_frames = 0;
    abilities.profiles.back().abilities.pop_back();
    expect(read(20).status == Status::disabled, "wrapper declaration alone cannot enable Hunt");
    abilities.profiles.back().abilities.emplace_back().kind = Kind::hunt;

    ui::ReadyAbilities states;
    const auto refresh = [&] {
        states.stage({{10, hunt, read(10)}, {12, hunt, read(12)}, {20, hunt, read(20)}});
    };
    ui::AbilityButton button;
    button.ability = hunt;
    button.units = {20, 12, 10};
    locked = true;
    refresh();
    expect(!ui::ability_click(button, false, states) && read(20).status == Status::active,
        "an active and a movement-locked group neither activate nor cancel together");
    locked = false;
    refresh();
    const auto click = ui::ability_click(button, false, states);
    const auto on = click ? cards.intent(*click, states) : std::nullopt;
    expect(on && on->units == std::vector<sim::EntityId>{10} && scheduler.issue(*on),
        "mixed group submits only ready roots, once");
    refresh();
    expect(click && !cards.intent(*click, states) && !ui::ability_click(button, false, states),
        "the pending root suppresses another request from either card");
    const auto submitted = scheduler.take(0);
    const auto* payload = submitted.size() == 1 ? std::get_if<tactical::AbilityPayload>(&submitted[0].payload) : nullptr;
    expect(payload && *payload == tactical::AbilityPayload{Kind::hunt, tactical::AbilityAction::activate},
        "the scheduler sends Hunt without an object or position");
    scheduler.present_snapshot(1);
    live[11].abilities[1] = second = active;
    locked = true;
    refresh();
    const std::vector<ui::CardUnit> selection{unit(10, "Hunters", defend, hunt)};
    const auto bar = ui::ability_bar(ui::layout_unit_cards(selection, 24), selection, states, nullptr);
    expect(bar.marks.size() == 1 && bar.marks.front().second && !bar.marks.front().dial,
        "physical activation marks the secondary button");
    const auto off = ui::ability_click(button, false, states);
    const auto cancel = off ? cards.intent(*off, states) : std::nullopt;
    expect(cancel && cancel->units == std::vector<sim::EntityId>{10, 20}
        && cancel->ability_action == tactical::AbilityAction::deactivate && scheduler.issue(*cancel),
        "cancel all active roots even while locked");
    if (!off) return;
    auto invalid = *off;
    invalid.target = 9;
    expect(!cards.intent(invalid, states), "Hunt rejects a target");
    invalid = *off;
    invalid.kind = ui::AbilityRequest::Kind::autofire_on;
    expect(!cards.intent(invalid, states), "manual Hunt refuses autofire");
    const auto cancelled = scheduler.take(1);
    const auto* stop = cancelled.size() == 1 ? std::get_if<tactical::AbilityPayload>(&cancelled[0].payload) : nullptr;
    expect(stop && *stop == tactical::AbilityPayload{Kind::hunt, tactical::AbilityAction::deactivate},
        "the scheduler sends an untargeted cancellation");
    scheduler.present_snapshot(2);
    live.erase(20);
    refresh();
    expect(!cards.intent(*off, states), "a lost root cannot partially cancel the group");
}

void test_land_spread() {
    namespace tactical = sim::tactical;
    using Status = ui::AbilityStatus;
    const auto spread = ui::ability_index("SPREAD_OUT");
    expect(hotkey({}, "Ctrl+Z") == spread && !ui::ability_targeted(spread), "spread hotkey uses the untargeted button");
    const std::map<sim::EntityId, sim::EntityId> roots{{11, 10}, {12, 10}, {13, 10}, {21, 20}};
    const std::map<sim::EntityId, std::vector<sim::EntityId>> members{{10, {11, 12, 13}}, {20, {21}}};
    const ui::LandAbilityCards cards{roots, members};
    std::map<sim::EntityId, tactical::TacticalInstance> live;
    for (const auto& [member, company] : roots) {
        live[company].entity_id = company;
        if (member != 13) live[member].entity_id = member;
    }
    const auto lookup = [&](sim::EntityId id) {
        const auto row = live.find(id);
        return row == live.end() ? nullptr : &row->second;
    };
    ui::CommandScheduler scheduler(1);
    scheduler.present_snapshot(0);
    const auto allowed = [&](const tactical::TacticalInstance& company) {
        ui::TacticalIntent pending;
        pending.verb = ui::TacticalVerb::ability;
        pending.unit_ability = tactical::AbilityKind::spread_out;
        pending.units = {company.entity_id};
        return company.owner == 1 && !scheduler.consumed(pending);
    };
    tactical::AbilityTable abilities;
    for (const sim::EntityId id : {10U, 11U}) {
        auto& profile = abilities.profiles.emplace_back();
        profile.type_id = id;
        live[id].type_id = id;
        profile.abilities.emplace_back().kind = tactical::AbilityKind::spread_out;
    }
    const auto read = [&](sim::EntityId id) { return cards.state(id, lookup, allowed, abilities); };
    tactical::AbilityStatus ready;
    ready.kind = tactical::AbilityKind::spread_out;
    ready.ready = true;
    auto active = ready;
    active.active = true;
    live[10].owner = 1;
    live[12].abilities.emplace_back().active = true;
    expect(read(10).status == Status::disabled, "unrelated active slots never mark a company active");
    live[11].abilities = {active};
    expect(read(10).status == Status::active, "a member holder counts even when the root has no slot");
    live[11].abilities.clear();
    live[10].abilities = {ready};
    expect(read(10).status == Status::ready && read(11).status == Status::ready, "root-only holder on either card");
    expect(read(13).status == Status::disabled && read(99).status == Status::disabled, "dead and unmapped cards cannot issue");
    live[11].abilities = {active};
    expect(read(10).status == Status::disabled, "a partial switch cannot safely repeat on the whole company");
    live[11].abilities = {ready};
    auto& cooling = live[11].abilities.front();
    cooling.ready = false;
    cooling.remaining_frames = 1;
    cooling.total_frames = 4;
    expect(read(10) == ui::UnitAbilityState{Status::recharging, 0.75}, "a cooling holder prevents activation");
    cooling = ready;
    auto& root_slots = abilities.profiles[0].abilities;
    auto& member_slots = abilities.profiles[1].abilities;
    expect(read(10).status == Status::ready, "untimed holders can switch on together");
    member_slots.front().expiration_frames = 30;
    expect(read(10).status == Status::disabled && read(11).status == Status::disabled,
        "timed member would leave the untimed root on");
    live[11].abilities.clear();
    expect(read(10).status == Status::ready, "an absent spread slot contributes no duration");
    live[11].abilities = {ready};
    auto dead = live.extract(11);
    expect(read(10).status == Status::ready, "a dead timed member contributes no duration");
    live.insert(std::move(dead));
    root_slots.front().expiration_frames = 60;
    expect(read(10).status == Status::ready, "different finite durations eventually both expire");
    member_slots.front().expiration_frames = 0;
    expect(read(10).status == Status::disabled, "timed root would leave the untimed member on");
    // The member publishes an unrelated slot before spread and another spread row after it.
    auto other = ready;
    other.kind = tactical::AbilityKind::sprint;
    live[11].abilities = {other, ready, ready};
    member_slots.resize(3);
    member_slots[0].kind = other.kind;
    member_slots[1].kind = member_slots[2].kind = ready.kind;
    member_slots[0].expiration_frames = member_slots[2].expiration_frames = 60;
    expect(read(10).status == Status::disabled, "only the first matching spread row supplies the duration");
    live[11].abilities = {ready};
    member_slots.resize(1);
    member_slots.front().kind = ready.kind;
    member_slots.front().expiration_frames = 0;
    root_slots.front().expiration_frames = 0;
    live[20].abilities = {active};
    expect(read(21).status == Status::disabled, "a member cannot bypass company control");
    live[20].owner = 1;

    ui::ReadyAbilities states;
    const auto refresh = [&] {
        states.stage({{10, spread, read(10)}, {11, spread, read(11)}, {12, spread, read(12)}, {20, spread, read(20)}});
    };
    refresh();
    ui::AbilityButton button;
    button.ability = spread;
    button.units = {11, 12, 10, 20};
    const auto click = ui::ability_click(button, false, states);
    const auto intent = click ? cards.intent(*click, states) : std::nullopt;
    expect(intent && intent->units == std::vector<sim::EntityId>{10} && scheduler.issue(*intent),
        "mixed group activates only the ready company once");
    refresh();
    expect(!ui::ability_click(button, false, states) && click && !cards.intent(*click, states),
        "pending company suppresses repeated activation and prevents group switch-off");
    const auto commands = scheduler.take(0);
    const auto* payload = commands.size() == 1 ? std::get_if<tactical::AbilityPayload>(&commands.front().payload) : nullptr;
    expect(payload && *payload == tactical::AbilityPayload{tactical::AbilityKind::spread_out, tactical::AbilityAction::activate},
        "one untargeted spread command");
    scheduler.present_snapshot(1);
    member_slots.front().expiration_frames = 30;
    live[10].abilities = {active};
    live[11].abilities = {active};
    live[11].abilities.front().total_frames = 30;
    live[11].abilities.front().remaining_frames = 15;
    expect(read(10).status == Status::active, "mixed durations still allow an all-active switch-off");
    refresh();
    const auto off = ui::ability_click(button, false, states);
    const auto stop = off ? cards.intent(*off, states) : std::nullopt;
    expect(stop && stop->units == std::vector<sim::EntityId>{10, 20}
        && stop->ability_action == tactical::AbilityAction::deactivate && click && !cards.intent(*click, states),
        "all actual holders active allows only deactivation, ignoring absent slots and dead members");
    const std::vector<ui::CardUnit> selection{unit(10, "Company", spread)};
    const auto layout = ui::layout_unit_cards(selection, 24);
    expect(ui::ability_bar(layout, selection, states, nullptr).marks.size() == 1, "active company marks the card");
    if (!off) return;
    auto invalid = *off;
    invalid.target = 9;
    expect(!cards.intent(invalid, states), "no object target");
    invalid.target = sim::invalid_entity_id;
    invalid.position.emplace();
    expect(!cards.intent(invalid, states), "no point target");
    invalid = *off;
    invalid.targeted = true;
    expect(!cards.intent(invalid, states), "no targeting mode");
    invalid = *off;
    invalid.kind = ui::AbilityRequest::Kind::autofire_on;
    expect(!cards.intent(invalid, states), "no autofire");
    invalid = *off;
    invalid.ability = turbo;
    expect(!cards.intent(invalid, states), "other abilities stay outside the land toggle");
    live.erase(10);
    refresh();
    expect(read(11).status == Status::disabled && !cards.intent(*off, states),
        "a lost root invalidates a stale group deactivation");
}

void test_land_member_button(std::string_view name, sim::tactical::AbilityKind kind) {
    namespace tactical = sim::tactical;
    using Status = ui::AbilityStatus;
    const auto ability = ui::ability_index(name);
    const bool jump = kind == tactical::AbilityKind::jet_pack;
    const bool area = kind == tactical::AbilityKind::barrage;
    const bool object = kind == tactical::AbilityKind::maximum_firepower;
    expect(ui::land_toggle_kind(ability) == kind && ui::ability_targeted(ability) == (jump || object || area), "land card route");
    const std::map<sim::EntityId, sim::EntityId> roots{{11, 10}, {12, 10}};
    const std::map<sim::EntityId, std::vector<sim::EntityId>> members{{10, {11, 12}}};
    const ui::LandAbilityCards cards{roots, members};
    tactical::AbilityTable abilities;
    auto& profile = abilities.profiles.emplace_back();
    profile.type_id = 1;
    profile.abilities.emplace_back().kind = kind;
    std::map<sim::EntityId, tactical::TacticalInstance> live;
    for (const auto id : {10U, 11U, 12U}) {
        auto& body = live[id];
        body.entity_id = id;
        body.owner = 1;
        body.type_id = 1;
        auto& slot = body.abilities.emplace_back();
        slot.kind = kind;
        if (kind == tactical::AbilityKind::shield_flare) {
            auto& health = body.durability.emplace();
            health.hull = health.shields.emplace(sim::math::Fixed::from_raw(1));
        }
        slot.active = id == 10; // a stale company mirror
        slot.ready = id != 10;
    }
    const auto read = [&](sim::EntityId id) {
        return cards.member_state(kind, id, [&](auto key) { return &live.at(key); },
            [](const auto& body) { return body.owner == 1; },
            [](auto, const auto& holders, bool) { return holders.size() == 2; }, abilities);
    };
    ui::ReadyAbilities states;
    const auto refresh = [&] { states.stage({{10, ability, read(10)}, {11, ability, read(11)}}); };
    refresh();
    ui::AbilityButton button;
    button.ability = ability;
    button.units = {11, 10};
    auto click = ui::ability_click(button, false, states);
    expect(click && click->kind == ui::AbilityRequest::Kind::activate, "physical slots ready");
    if (!click) return;
    if (object) {
        expect(!cards.intent(*click, states), "maximum firepower waits for a victim");
        click->target = 55;
    }
    if (jump || area) {
        expect(!cards.intent(*click, states), "wait for the world click");
        click->position = sim::math::Vec3{sim::math::Fixed::from_raw(123), sim::math::Fixed::from_raw(456), {}};
    }
    const auto intent = cards.intent(*click, states);
    ui::CommandScheduler scheduler(1);
    scheduler.present_snapshot(0);
    expect(intent && intent->units == std::vector<sim::EntityId>{10} && scheduler.issue(*intent), "one company order");
    const auto commands = scheduler.take(0);
    const auto* payload = commands.size() == 1 ? std::get_if<tactical::AbilityPayload>(&commands.front().payload) : nullptr;
    const auto* point = commands.size() == 1 ? std::get_if<tactical::AreaAbilityPayload>(&commands.front().payload) : nullptr;
    if (area) expect(point && point->ability == kind && point->point == click->position, "scheduled barrage point");
    else expect(payload && payload->ability == kind && payload->action == tactical::AbilityAction::activate
        && payload->target == click->target && payload->position == click->position, "scheduled ability and destination");
    auto& slot = live[12].abilities.front();
    slot.ready = false;
    slot.total_frames = 8;
    slot.remaining_frames = 6;
    refresh();
    expect(read(10).status == Status::recharging && read(11).recharge == 0.25 && !cards.intent(*click, states),
        "one cooling holder vetoes a stale activation");
    if (!jump) {
        slot.active = true;
        expect(read(10).status == Status::disabled, "mixed switches cannot toggle");
        live[11].abilities.front() = slot;
        refresh();
        const auto off = ui::ability_click(button, false, states);
        const auto cancel = off ? cards.intent(*off, states) : std::nullopt;
        expect(read(10).recharge == 0.75 && cancel && cancel->ability_action == tactical::AbilityAction::deactivate,
            "active holders can switch off");
    }
    live[12].owner = 2;
    expect(read(10).status == Status::disabled, "stale owner vetoes the company");
}

void test_land_payload_button(std::string_view name, sim::tactical::AbilityKind kind) {
    namespace tactical = sim::tactical;
    using Kind = tactical::AbilityKind;
    using Status = ui::AbilityStatus;
    const auto ability = ui::ability_index(name);
    const bool object = kind == Kind::sticky_bomb || kind == Kind::place_remote_bomb || kind == Kind::summon;
    const bool point = kind == Kind::proximity_mines || kind == Kind::radioactive_contaminate;
    expect(ui::land_toggle_kind(ability) == kind && ui::ability_targeted(ability) == (object || point), "payload route");
    const std::map<sim::EntityId, sim::EntityId> roots{{11, 10}};
    const std::map<sim::EntityId, std::vector<sim::EntityId>> members{{10, {11}}};
    const ui::LandAbilityCards cards{roots, members};
    tactical::AbilityTable abilities;
    auto& profile = abilities.profiles.emplace_back();
    profile.type_id = 1;
    auto& spec = profile.abilities.emplace_back();
    spec.kind = kind;
    if (kind != Kind::detonate_remote_bomb) spec.land_payload.emplace();
    tactical::TacticalInstance company{}, member{};
    company.entity_id = 10;
    member.entity_id = 11;
    member.type_id = 1;
    const auto read = [&] {
        return cards.state(10, [&](auto id) { return id == 10 ? &company : &member; },
            [](const auto&) { return true; }, abilities, kind);
    };
    expect(read().status == Status::disabled, "no payload holder");
    auto& slot = member.abilities.emplace_back();
    slot.kind = kind;
    slot.ready = true;
    ui::ReadyAbilities states;
    states.stage({{10, ability, read()}});
    ui::AbilityButton button;
    button.ability = ability;
    button.units = {10};
    auto click = ui::ability_click(button, false, states);
    expect(click && click->kind == ui::AbilityRequest::Kind::activate, "ready payload holder");
    if (!click) return;
    if (object || point) expect(!cards.intent(*click, states), "wait for target");
    if (object) click->target = 55;
    if (point) click->position = sim::math::Vec3{sim::math::Fixed::from_raw(123), {}, {}};
    const auto intent = cards.intent(*click, states);
    ui::CommandScheduler scheduler(1);
    scheduler.present_snapshot(0);
    expect(intent && scheduler.issue(*intent), "issue payload order");
    const auto commands = scheduler.take(0);
    const auto* payload = commands.size() == 1 ? std::get_if<tactical::AbilityPayload>(&commands.front().payload) : nullptr;
    expect(payload && payload->ability == kind && payload->target == click->target && payload->position == click->position,
        "preserve payload target");
    slot.ready = false;
    slot.total_frames = 8;
    slot.remaining_frames = 6;
    states.stage({{10, ability, read()}});
    expect(read().status == Status::recharging && read().recharge == 0.25 && !cards.intent(*click, states),
        "recharging payload rejects a stale click");
}

void test_land_deploy() {
    namespace tactical = sim::tactical;
    using Kind = tactical::AbilityKind;
    using Status = ui::AbilityStatus;
    for (const auto name : {"SELF_DESTRUCT", "UNTARGETED_STICKY_BOMB", "DEPLOY_TROOPERS", "DETONATE_REMOTE_BOMB"})
        expect(ui::land_toggle_kind(ui::ability_index(name)) != Kind::none && !ui::ability_targeted(ui::ability_index(name)),
            "untargeted land payload is routed by its button");
    for (const auto name : {"STICKY_BOMB", "PLACE_REMOTE_BOMB", "PROXIMITY_MINES", "RADIOACTIVE_CONTAMINATE", "SUMMON"})
        expect(ui::land_toggle_kind(ui::ability_index(name)) != Kind::none && ui::ability_targeted(ui::ability_index(name)),
            "aimed land payload asks for a target");
    const auto deploy = ui::ability_index("DEPLOY");
    expect(hotkey({}, "Ctrl+D") == deploy && !ui::ability_targeted(deploy), "DEPLOY is an untargeted button");
    const std::map<sim::EntityId, sim::EntityId> roots{{11, 10}, {21, 20}, {31, 30}};
    std::map<sim::EntityId, std::vector<sim::EntityId>> members{{10, {11}}, {20, {21}}, {30, {31}}};
    const ui::LandAbilityCards cards{roots, members};
    tactical::LandSessionContent land;
    tactical::AbilityTable abilities;
    std::map<sim::EntityId, tactical::TacticalInstance> live;
    for (const auto& [member, root] : roots) {
        live[root].entity_id = root;
        live[member].entity_id = member;
        live[root].owner = live[member].owner = 1;
        live[root].type_id = 100;
        live[member].type_id = member;
        // Even the spotter has a wrapper with a contradictory active mirror.
        auto& mirror = live[root].abilities.emplace_back();
        mirror.kind = Kind::deploy;
        mirror.active = true;
        if (member == 21) continue;
        auto& profile = abilities.profiles.emplace_back();
        profile.type_id = member;
        for (const auto kind : {Kind::jet_pack, Kind::deploy}) {
            profile.abilities.emplace_back().kind = kind;
            auto& slot = live[member].abilities.emplace_back();
            slot.kind = kind;
            slot.ready = true;
        }
    }
    const auto lookup = [&](sim::EntityId id) {
        const auto row = live.find(id);
        return row == live.end() ? nullptr : &row->second;
    };
    sim::EntityId denied{};
    const auto controlled = [&](const auto& unit) { return unit.entity_id != denied && unit.owner == 1; };
    bool physical = true;
    const auto allowed = [&](sim::EntityId root, sim::EntityId member) {
        return physical && roots.at(member) == root;
    };
    const auto read = [&](sim::EntityId id) { return cards.deploy_state(id, lookup, controlled, allowed, land, abilities); };
    land.fire_deployments[11].body = {false, true};
    expect(read(10).status == Status::disabled, "an unclocked fire policy cannot deploy");
    land.fire_deployments[11].clocks = tactical::LandFireDeployment::Clocks{}; // clang rejects emplace() here
    land.builders.try_emplace(31);
    expect(read(10).status == Status::ready && read(11).status == Status::ready && read(30).status == Status::ready,
        "physical second slot on both card shapes and the independent builder");
    expect(read(20).status == Status::disabled && read(21).status == Status::disabled, "spotter ignores the company mirror");
    denied = 10;
    expect(read(11).status == Status::disabled, "member cannot bypass root visibility or control");
    denied = 11;
    expect(read(10).status == Status::disabled, "root cannot bypass member visibility or control");
    denied = 0;
    live[11].script_hidden = true;
    expect(read(10).status == Status::disabled, "hidden body");
    live[11].script_hidden = false;
    live[10].script_unselectable = true;
    expect(read(11).status == Status::disabled, "unselectable wrapper");
    live[10].script_unselectable = false;
    auto passenger = live.extract(11);
    expect(read(10).status == Status::disabled, "detached passenger with a stale roster");
    live.insert(std::move(passenger));
    members[10].push_back(31);
    expect(read(10).status == Status::disabled, "mixed roster cannot switch a sibling");
    members[10].pop_back();
    abilities.profiles.front().abilities.back().expiration_frames = 1;
    expect(read(10).status == Status::disabled, "timed deployment cannot enter");
    abilities.profiles.front().abilities.back().expiration_frames = 0;
    auto& slot = live[11].abilities.back();
    slot.ready = false;
    expect(read(10).status == Status::disabled, "inactive slot must pass readiness");
    slot.ready = true;
    live[31].abilities.back().active = true;
    ui::ReadyAbilities states;
    const auto refresh = [&] {
        states.stage({{10, deploy, read(10)}, {11, deploy, read(11)}, {20, deploy, read(20)}, {30, deploy, read(30)}});
    };
    refresh();
    const std::vector<ui::CardUnit> selection{unit(10, "Battery", ui::ability_index("JET_PACK"), deploy)};
    const auto layout = ui::layout_unit_cards(selection, 24);
    const auto bar = ui::ability_bar(layout, selection, states, nullptr);
    const auto* button = find(bar, deploy);
    expect(button && button->second && !button->disabled && !button->icon.empty(), "usable second-slot deploy button");
    if (!button) return;
    auto group = *button;
    group.units = {30, 11, 20, 10};
    const auto click = ui::ability_click(group, false, states);
    const auto intent = click ? cards.intent(*click, states) : std::nullopt;
    ui::CommandScheduler scheduler(1);
    scheduler.present_snapshot(0);
    expect(intent && intent->units == std::vector<sim::EntityId>{10} && scheduler.issue(*intent) && scheduler.consumed(*intent),
        "one ready root, excluding the spotter and the active builder");
    const auto commands = scheduler.take(0);
    const auto* payload = commands.size() == 1 ? std::get_if<tactical::AbilityPayload>(&commands.front().payload) : nullptr;
    expect(payload && *payload == tactical::AbilityPayload{Kind::deploy, tactical::AbilityAction::activate},
        "ordinary untargeted deployment payload");
    slot.active = true;
    slot.ready = false;
    refresh();
    const auto marked = ui::ability_bar(layout, selection, states, nullptr);
    expect(marked.marks.size() == 1 && marked.marks.front().second && !marked.marks.front().dial,
        "active untimed member marks the second slot");
    expect(!ui::ability_click(group, false, states) && click && !cards.intent(*click, states),
        "blocked plus active cannot be mistaken for an all-active group or repeat activation");
    group.units = {30, 11, 10};
    const auto off = ui::ability_click(group, false, states);
    const auto pack = off ? cards.intent(*off, states) : std::nullopt;
    expect(pack && pack->unit_ability == Kind::deploy && pack->ability_action == tactical::AbilityAction::deactivate
        && pack->units == std::vector<sim::EntityId>{10, 30}, "switch-off bypasses ready and deduplicates roots");
    if (!off) return;
    auto invalid = *off;
    invalid.kind = ui::AbilityRequest::Kind::autofire_on;
    expect(!cards.intent(invalid, states), "manual deployment only");
    invalid = *off;
    invalid.position.emplace();
    expect(!cards.intent(invalid, states), "no ground target");
    physical = false;
    refresh();
    expect(read(30).status == Status::disabled && !cards.intent(*off, states), "a new physical veto invalidates pack-up");
    expect(ui::land_toggle_kind(turbo) == Kind::none, "turbo remains unavailable on land");
    expect(ui::land_toggle_kind(ui::ability_index("STEALTH")) == Kind::stealth
        && ui::land_toggle_kind(ui::ability_index("FORCE_CLOAK")) == Kind::force_cloak,
        "land cloak switches resolve to their own ability kinds");
}

// #7186, CU-09, WHE-14: the pointer asks the aimed ability's authored filter, per ability family.
sim::tactical::SpecialAbilityProfile handler(const sim::tactical::SpecialAbilityKind kind,
                                             const std::uint64_t applicable, const std::uint64_t excluded = 0) {
    sim::tactical::SpecialAbilityProfile profile;
    profile.kind = kind;
    profile.filter.applicable_categories = applicable;
    profile.filter.excluded_categories = excluded;
    return profile;
}

void test_target_filter() {
    using Kind = sim::tactical::SpecialAbilityKind;
    constexpr std::uint32_t tractor_beam = 30, energy_weapon = 31, lucky_shot = 34, concentrate_fire = 37, super_laser = 55;
    constexpr std::uint64_t capital = 1, corvette = 2, frigate = 4, fighter = 8, bomber = 16;
    constexpr sim::tactical::TypeId fighter_type = 77, falcon_type = 78;
    const std::vector<sim::tactical::SpecialAbilityProfile> piett_like{
        handler(Kind::energy_weapon, capital | corvette | frigate)};
    expect(ui::ability_target_admitted(piett_like, energy_weapon, 1, frigate),
        "#7186: a category the beam lists is aimable");
    expect(!ui::ability_target_admitted(piett_like, energy_weapon, fighter_type, fighter),
        "#7186: a craft whose category the beam does not list is refused under the pointer");
    expect(!ui::ability_target_admitted(piett_like, energy_weapon, fighter_type, fighter | bomber),
        "#7186: a multi-category craft with no listed category stays refused");

    const std::vector<sim::tactical::SpecialAbilityProfile> stock_like{
        handler(Kind::energy_weapon, capital | corvette | frigate | fighter | bomber)};
    expect(ui::ability_target_admitted(stock_like, energy_weapon, fighter_type, fighter),
        "a filter that lists Fighter admits a fighter, as the authored data says");

    auto tractor = handler(Kind::tractor_beam, corvette | frigate);
    tractor.filter.applicable_types = {falcon_type};
    tractor.filter.excluded_types = {falcon_type};
    const std::vector<sim::tactical::SpecialAbilityProfile> tractor_like{tractor};
    expect(ui::ability_target_admitted(tractor_like, tractor_beam, falcon_type, fighter),
        "WHE-14: an explicit type admits ahead of the categories and the exclusions");
    expect(!ui::ability_target_admitted(tractor_like, tractor_beam, fighter_type, fighter),
        "the tractor beam refuses an unlisted craft");

    const std::vector<sim::tactical::SpecialAbilityProfile> excluded{
        handler(Kind::leech_shields, capital | frigate, frigate)};
    expect(!ui::ability_target_admitted(excluded, 58, 1, frigate), "an excluded category refuses");

    expect(!ui::ability_target_admitted(std::vector{handler(Kind::super_laser, capital)}, super_laser, 1, fighter),
        "SUPER_LASER reads its own handler filter");
    expect(ui::ability_target_admitted(std::vector{handler(Kind::super_laser, capital | frigate)}, super_laser, 1, capital),
        "the super-laser switch click aims at a capital ship its handler lists");
    expect(ui::ability_target_admitted(std::vector{handler(Kind::energy_weapon, frigate)}, super_laser, 1, fighter),
        "a holder with no SUPER_LASER handler leaves the order to the sim, never refused under the pointer");
    expect(!ui::ability_target_admitted(std::vector{handler(Kind::lucky_shot, frigate)}, lucky_shot, 1, fighter),
        "LUCKY_SHOT reads its own handler filter");
    expect(!ui::ability_target_admitted(std::vector{handler(Kind::concentrate_fire, 0)}, concentrate_fire, 1, fighter),
        "CONCENTRATE_FIRE reads its own handler filter (empty categories admit nothing)");
    expect(!ui::ability_target_admitted(std::vector{handler(Kind::ion_cannon_shot, frigate)}, ion_cannon_shot, 1, fighter),
        "ION_CANNON_SHOT reads its own handler filter");

    // No handler of the aimed kind: nothing to apply here, the order stays the authority.
    expect(ui::ability_target_admitted(piett_like, tractor_beam, fighter_type, fighter),
        "another ability's handler is not this ability's filter");
    expect(ui::ability_target_admitted({}, energy_weapon, fighter_type, fighter), "no handler admits");
    expect(ui::ability_target_admitted(piett_like, defend, fighter_type, fighter), "a non-object ability admits");

    // Two handlers of one kind: any admitting one is enough.
    const std::vector<sim::tactical::SpecialAbilityProfile> two{
        handler(Kind::energy_weapon, capital), handler(Kind::energy_weapon, fighter)};
    expect(ui::ability_target_admitted(two, energy_weapon, fighter_type, fighter), "any handler of the kind may admit");
}

// CU-09: beyond the filter, the pointer applies the order path's own target gates to the published instance.
void test_target_state_gates() {
    using Kind = sim::tactical::SpecialAbilityKind;
    constexpr std::uint32_t tractor_beam = 30, energy_weapon = 31, lucky_shot = 34, concentrate_fire = 37, super_laser = 55, leech_shields = 58;
    constexpr std::uint64_t frigate = 4;
    constexpr sim::tactical::TypeId ship = 77;
    const auto fixed = [](const std::int64_t value) { return sim::math::Fixed::from_raw(value * sim::math::Fixed::scale); };
    sim::tactical::CombatTable combat;
    sim::tactical::CombatProfile profile; profile.type_id = ship; profile.living_projectile_collision = true;
    combat.profiles = {profile};
    sim::tactical::MotionTable motion;
    sim::tactical::MotionProfile mover; mover.type_id = ship;
    motion.profiles = {mover};
    sim::tactical::TacticalInstance victim;
    victim.type_id = ship; victim.category_bits = frigate;
    victim.durability.emplace();
    victim.durability->hull = fixed(100); victim.durability->shields = fixed(50); victim.durability->shields_online = victim.durability->shield_generator_online = true;
    struct Row { Kind kind; std::uint32_t ability; bool dead, nebula, shieldless, no_collision, immobile; };
    // Whether each kind still admits the target in that condition (WHE-24/57, WLK-01, AB-70, U-09).
    const std::vector<Row> rows{
        {Kind::energy_weapon, energy_weapon, false, false, true, false, true},
        {Kind::tractor_beam, tractor_beam, false, false, true, true, false},
        {Kind::leech_shields, leech_shields, false, false, false, true, true},
        {Kind::super_laser, super_laser, false, false, true, true, true},
        {Kind::lucky_shot, lucky_shot, false, false, true, true, true},
        {Kind::ion_cannon_shot, ion_cannon_shot, true, false, true, true, true},
        {Kind::concentrate_fire, concentrate_fire, true, true, true, true, true},
    };
    for (const auto& row : rows) {
        const std::vector<sim::tactical::SpecialAbilityProfile> handlers{handler(row.kind, frigate)};
        const auto admits = [&](const sim::tactical::TacticalInstance& target, const sim::tactical::CombatTable& bodies,
                                const sim::tactical::MotionTable& movers) {
            return ui::ability_target_admitted(handlers, row.ability, ui::ability_target_state(target, &bodies, &movers));
        };
        expect(admits(victim, combat, motion), "CU-09: an ordinary listed ship is aimable");
        auto dead = victim; dead.durability->hull = {};
        expect(admits(dead, combat, motion) == row.dead, "CU-09: the living-target gate");
        auto fogged = victim; fogged.in_nebula = true;
        expect(admits(fogged, combat, motion) == row.nebula, "CU-09: the nebula gate");
        auto drained = victim; drained.durability->shields = sim::math::Fixed{};
        auto offline = victim; offline.durability->shields_online = offline.durability->shield_generator_online = false;
        auto unshielded = victim; unshielded.durability->shields.reset();
        expect(admits(drained, combat, motion) == row.shieldless && admits(offline, combat, motion) == row.shieldless
            && admits(unshielded, combat, motion) == row.shieldless, "CU-09: the shields-up gate");
        // An ion storm takes the published shield offline, not its generator: the order still accepts the ship.
        auto stormy = victim; stormy.in_ion_storm = true; stormy.durability->shields_online = false;
        expect(admits(stormy, combat, motion), "CU-09: an ion storm refuses no aimed ability");
        auto ghost = combat; ghost.profiles.front().living_projectile_collision = false;
        expect(admits(victim, ghost, motion) == row.no_collision, "CU-09: the living projectile collision gate");
        expect(admits(victim, combat, {}) == row.immobile, "CU-09: the ship locomotor gate");
        auto other = victim; other.category_bits = 1;
        expect(!admits(other, combat, motion), "CU-09: the authored filter still applies");
    }
    // A running leech keeps its target when the shields fall; only a new activation needs them up (WLS-02).
    sim::tactical::SpecialTargetState spent; spent.categories = frigate; spent.shields_up = false;
    expect(!sim::tactical::special_target_admitted(handler(Kind::leech_shields, frigate), spent)
        && sim::tactical::special_target_admitted(handler(Kind::leech_shields, frigate), spent, false),
        "CU-09: the shields-up gate belongs to the activation");
    // Unknown content leaves its gates open: the simulation stays the authority.
    expect(ui::ability_target_admitted(std::vector{handler(Kind::tractor_beam, frigate)}, tractor_beam,
        ui::ability_target_state(victim, nullptr, nullptr)), "CU-09: missing tables refuse nothing");
}

} // namespace

int main(int argc, char** argv) {
    using Kind = sim::tactical::AbilityKind;
    if (argc == 2) {
        const std::string_view name{argv[1]};
        if (name == "STEALTH") test_land_member_button(name, Kind::stealth);
        else if (name == "FORCE_CLOAK") test_land_member_button(name, Kind::force_cloak);
        else if (name == "POWER_TO_WEAPONS") test_land_member_button(name, Kind::power_to_weapons);
        else if (name == "SPRINT") test_land_member_button(name, Kind::sprint);
        else if (name == "JET_PACK") test_land_member_button(name, Kind::jet_pack);
        else if (name == "SHIELD_FLARE") test_land_member_button(name, Kind::shield_flare);
        else if (name == "BARRAGE") test_land_member_button(name, Kind::barrage);
        else if (name == "MAXIMUM_FIREPOWER") test_land_member_button(name, Kind::maximum_firepower);
        else if (name == "MISSILE_SHIELD") test_land_member_button(name, Kind::missile_shield);
        else if (name == "LASER_DEFENSE") test_land_member_button(name, Kind::laser_defense);
        else if (name == "ROCKET_ATTACK") test_land_member_button(name, Kind::rocket_attack);
        else if (name == "STIM_PACK") test_land_member_button(name, Kind::stim_pack);
        else if (name == "SWAP_WEAPONS") test_land_member_button(name, Kind::swap_weapons);
        else if (name == "SELF_DESTRUCT") test_land_payload_button(name, Kind::self_destruct);
        else if (name == "UNTARGETED_STICKY_BOMB") test_land_payload_button(name, Kind::untargeted_sticky_bomb);
        else if (name == "STICKY_BOMB") test_land_payload_button(name, Kind::sticky_bomb);
        else if (name == "PROXIMITY_MINES") test_land_payload_button(name, Kind::proximity_mines);
        else if (name == "PLACE_REMOTE_BOMB") test_land_payload_button(name, Kind::place_remote_bomb);
        else if (name == "DETONATE_REMOTE_BOMB") test_land_payload_button(name, Kind::detonate_remote_bomb);
        else if (name == "RADIOACTIVE_CONTAMINATE") test_land_payload_button(name, Kind::radioactive_contaminate);
        else if (name == "SUMMON") test_land_payload_button(name, Kind::summon);
        else if (name == "DEPLOY_TROOPERS") test_land_payload_button(name, Kind::deploy_troopers);
        else return 2;
        return test::ui::failures() ? 1 : 0;
    }
    test_target_filter();
    test_target_state_gates();
    test_buttons();
    test_m2_roster_marks_resolve_icons();
    test_active_dial();
    test_second_ability();
    test_shared_icon_order();
    test_clicks();
    test_hotkeys();
    test_land_attacks();
    test_land_hunt();
    test_land_spread();
    test_land_deploy();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " ability button check(s) failed\n";
        return 1;
    }
    std::cout << "ui ability buttons passed\n";
    return 0;
}
