// #10578: why a defender sometimes does not see every attacking ship. Three hero ships that skip space combat (their
// galactic stealth) as their own fleet beside a transport fleet: the orbit panels and the stack tooltip list only the
// transports (WGUI-28/29), the pending-battle picture and the battle roster take every orbit fleet. In one fleet with
// the transports every ship is listed where the contents are known, the hero ships with the stealth mark, and none is
// named where they are not. Only one of the three is a named hero in the mod data.
#include "galactic_support.hpp"
#include "galactic/fleet_panels.hpp"
#include "galactic/fleet_stacks.hpp"
#include "galactic/live_battle_dialog_view.hpp"
#include "eawr/campaign/auto_resolve_live.hpp"
#include "eawr/campaign/conflict_policy.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <vector>

namespace {
namespace gc = eawr::sim::galactic;
namespace cp = eawr::campaign;
namespace view = eawr::viewer::galactic;
using galactic_test::expect;

constexpr gc::PlayerId empire = 1, rebel = 2;
constexpr gc::PlanetId endor = 10;
constexpr gc::TypeId transport = 100, ackbar = 301, fortressa = 302, rebel_one = 303, defender_ship = 400;

bool hero(const gc::TypeId type) { return type == ackbar || type == fortressa || type == rebel_one; }
std::string icon(const gc::TypeId type) {
    return type == ackbar ? "ackbar" : type == fortressa ? "fortressa" : type == rebel_one ? "rebel_one"
        : type == transport ? "transport" : "defender";
}
const std::vector<gc::FleetMember> transports{{21, transport}, {22, transport}, {23, transport}};
const std::vector<gc::FleetMember> heroes{{31, ackbar}, {32, fortressa}, {33, rebel_one}};

gc::GalacticSnapshot snapshot(const std::vector<gc::Fleet>& fleets, const bool knows_contents) {
    gc::ObserverSetup observer;
    observer.human_observers = {empire};
    observer.solo_reference_human = empire;
    observer.players = {{empire, false, false, 0, 0, {}}, {rebel, true, false, 0, 0, {}}};
    observer.types = {{transport, false, false, false}, {ackbar, false, false, false}, {fortressa, false, false, false},
        {rebel_one, false, false, false}, {defender_ship, false, false, false}};
    observer.planets = {{endor, 1, 1, 1, 1}};
    observer.planets.front().current_owner = observer.planets.front().current_controller = empire;
    auto rows = std::make_shared<std::vector<gc::ObservedPlanet>>();
    gc::ObservedPlanet row;
    row.player = empire; row.planet = endor; row.discovered = true;
    row.knowledge.fleet_presence = row.knowledge.fleet_count = true;
    row.knowledge.fleet_contents = knows_contents;
    rows->push_back(row);
    // The live actor facts: a type with initially enabled galactic stealth starts with combat skipping set (WGM-160,
    // covered by initial_ability_predicates in starting_forces_tests.cpp).
    auto actors = std::make_shared<std::vector<gc::CensusObject>>();
    for (const auto& fleet : fleets) for (const auto& member : fleet.members) {
        gc::CensusObject actor;
        actor.id = member.id; actor.original_type = actor.current_type = member.type;
        actor.owner = fleet.owner; actor.planet = endor;
        actor.combat_role = gc::ActorCombatRole::ordinary;
        actor.abilities.present = actor.abilities.combat_skip = hero(member.type);
        actors->push_back(actor);
    }
    std::sort(actors->begin(), actors->end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    return gc::GalacticSnapshot(0, {}, {{empire, 1, 0}, {rebel, 2, 0}}, {{endor, {}, empire}}, {}, fleets, {}, {}, {}, {},
        {}, {}, {}, {}, {}, {}, {}, std::move(observer), {}, {}, {}, rows, {}, {}, {}, {}, {}, {}, 0, {},
        std::move(actors));
}

struct Views {
    std::vector<gc::TypeId> panel, tooltip, battle;
    std::size_t panel_marks{}, tooltip_marks{};
    std::size_t tooltip_count{};
    std::string prompt_icon;
    std::uint32_t prompt_units{};
};

Views views(const std::vector<gc::Fleet>& fleets, const bool knows_contents = true) {
    Views out;
    const auto state = snapshot(fleets, knows_contents);
    const std::vector<gc::FleetDisplayType> traits{{transport, false, false, false, true, {}, 0},
        {ackbar, true, true, false, false, {}, 0}, {fortressa, false, false, false, false, {}, 0},
        {rebel_one, false, false, false, false, {}, 0}, {defender_ship, false, false, false, false, {}, 0}};
    const std::array<gc::FleetDisplayVisibility, 1> sight{{{endor, true}}};
    // Orbit panels and stack tooltip, as the defender.
    const auto seen = gc::observed_fleets(state, empire, traits, 32, sight);
    std::vector<const gc::ObservedFleet*> cards;
    for (const auto& card : seen.cards) cards.push_back(&card);
    const auto panels = view::plan_fleet_panels(cards, true, 32);
    if (panels.panel[0]) for (const auto& group : panels.panel[0]->groups) {
        for (std::size_t i = 0; i < group.count; ++i) out.panel.push_back(group.type.value_or(0));
        if (group.stealth) out.panel_marks += group.count;
    }
    for (const auto& stack : view::fleet_stack_icons(cards, {}, 0, rebel)) {
        if (stack.owner != rebel) continue;
        out.tooltip_count = stack.count;
        for (const auto& entry : stack.contents) {
            for (std::size_t i = 0; i < entry.count; ++i) out.tooltip.push_back(entry.type.value_or(0));
            if (entry.stealth) out.tooltip_marks += entry.count;
        }
    }
    // The battle: the transports arrive; the conflict gathers every orbit fleet of both sides.
    gc::GalacticEvent request;
    request.kind = gc::GalacticEventKind::movement_conflict;
    request.subject = 2; request.value = endor;
    const auto qualify = [](const gc::FleetMember& member, gc::PlayerId owner, eawr::sim::EntityId parent) {
        cp::AdmissionForce row;
        row.force = {member.id, member.type, owner, parent};
        row.faction = owner; row.space_allowed = true;
        row.skips_combat = hero(member.type); row.triggers_space = !row.skips_combat;
        return eawr::core::Result<cp::AdmissionForce>::success(row);
    };
    const auto presence = cp::collect_conflict_presence(state, request, qualify, [](const gc::Fleet&) {
        return eawr::core::Result<cp::OuterFleetFacts>::success({false, true, true, false});
    });
    expect(bool(presence), "#10578 conflict presence is collected");
    if (!presence) return out;
    expect(cp::admits_space_conflict(presence.value()), "#10578 the transports start the battle");
    cp::ConflictRecord record;
    record.id = 90; record.planet = endor; record.invader = rebel; record.defender = empire;
    record.forces = cp::live_conflict_force_manifest(record, presence.value());
    for (const auto& force : record.forces) if (force.owner == rebel) out.battle.push_back(force.type);
    // The prompt picture, as the defender.
    auto pending = std::make_shared<cp::PendingConflictView>();
    pending->conflict = record; pending->choice_ready = true;
    eawr::platform::LiveGameFrame frame;
    frame.pending_conflict = pending;
    view::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("Endor"); };
    names.side = [](auto) { return view::BattleDialogSide{}; };
    names.force = [](auto type) { return icon(type); };
    names.force_icon = [](auto type) { return icon(type); };
    names.force_health = [](auto type) {
        return std::optional<float>(type == fortressa ? 30.0F : hero(type) ? 20.0F : 5.0F);
    };
    const auto dialog = view::live_battle_dialog_view(frame, {1}, empire, {}, names);
    out.prompt_icon = dialog.sides[1].best_icon;
    out.prompt_units = static_cast<std::uint32_t>(dialog.sides[1].units);
    return out;
}

std::size_t count(const std::vector<gc::TypeId>& types, const gc::TypeId type) {
    return static_cast<std::size_t>(std::count(types.begin(), types.end(), type));
}
std::size_t hero_count(const std::vector<gc::TypeId>& types) {
    return count(types, ackbar) + count(types, fortressa) + count(types, rebel_one);
}
} // namespace

int case_galactic_stealth_hero_fleet_tests() {
    const gc::Fleet guard{1, empire, endor, {{11, defender_ship}}};
    const auto split = views({guard, {2, rebel, endor, transports}, {3, rebel, endor, heroes, 1}});
    expect(split.panel.size() == 3 && count(split.panel, transport) == 3, "#10578 split: the panel lists only the transports");
    expect(split.tooltip_count == 3 && split.tooltip.size() == 3 && count(split.tooltip, transport) == 3,
        "#10578 split: the tooltip lists only the transports");
    expect(split.prompt_units == 6 && split.prompt_icon == "fortressa", "#10578 split: the prompt picture shows a hidden hero ship");
    expect(split.battle.size() == 6 && hero_count(split.battle) == 3, "#10578 split: the hidden hero ships are in the battle");

    auto all = transports;
    all.insert(all.end(), heroes.begin(), heroes.end());
    const std::vector<gc::Fleet> one{guard, {2, rebel, endor, all}};
    const auto merged = views(one);
    expect(merged.panel.size() == 6 && hero_count(merged.panel) == 3 && merged.panel_marks == 3,
        "#10578 merged: the panel names the hero ships and marks them");
    expect(merged.tooltip_count == 6 && merged.tooltip.size() == 6 && hero_count(merged.tooltip) == 3
        && merged.tooltip_marks == 3, "#10578 merged: the tooltip names the hero ships and marks them");
    expect(merged.prompt_units == 6 && merged.prompt_icon == "fortressa" && merged.battle.size() == 6,
        "#10578 merged: prompt and battle are unchanged");
    const auto unknown = views(one, false);
    expect(unknown.panel.size() == 6 && count(unknown.panel, 0) == 6 && unknown.panel_marks == 0,
        "#10578 unknown contents: the panel names and marks nothing");
    expect(unknown.tooltip.size() == 6 && count(unknown.tooltip, 0) == 6 && unknown.tooltip_marks == 0,
        "#10578 unknown contents: the tooltip names and marks nothing");
    return galactic_test::failures ? 1 : 0;
}
