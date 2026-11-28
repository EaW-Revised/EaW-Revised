#include "eawr/presentation/ui/gc_battle_colours.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <map>
#include <set>
#include <span>
#include <string>

// Owner rule 11-28 (#8822, table v3): a viewer sees the colour split of its OWN battle side, in that side's FACTION colour order;
// the opponent stays plain. Players: 1 Rebels, 2 Underworld, 3 Empire, 4 a faction with no `Color`.
int main() {
    using namespace eawr;
    namespace ui = presentation::ui;
    using namespace sim::galactic;
    namespace tactical = sim::tactical;
    const auto human = [](unsigned seat, PlayerId player, unsigned slot) {
        return Seat{{seat}, player, sim::SeatKind::human, slot, true, player};
    };
    const auto ai = [](unsigned seat, PlayerId player) { return Seat{{seat}, player, sim::SeatKind::ai, 9, true, 0}; };
    const ui::BattleRgb rebel_red{200, 30, 30};
    const ui::BattleRgb rebel_off{100, 100, 100};
    const std::array<ui::BattleRgb, 2> rebel_list{{{0, 128, 128}, {255, 0, 128}}};
    const ui::BattleRgb under_gold{220, 180, 20};
    const ui::BattleRgb under_off{90, 60, 10};
    const std::array<ui::BattleRgb, 1> under_list{{{10, 200, 10}}};
    const ui::BattleRgb empire_blue{20, 40, 220};
    const ui::BattleRgb empire_off{50, 50, 50};
    const std::map<PlayerId, ui::GcSideLook> looks{
        {1, {rebel_red, rebel_off, {rebel_list.begin(), rebel_list.end()}}},
        {2, {under_gold, under_off, {under_list.begin(), under_list.end()}}},
        {3, {empire_blue, empire_off, {}}},
        {4, {std::nullopt, ui::BattleRgb{150, 150, 150}, {}}}};
    const std::map<PlayerId, tactical::TeamId> teams{{1, 1}, {3, 1}, {2, 2}, {4, 2}};
    const auto bind = [](unsigned seat, PlayerId player, sim::SeatKind kind = sim::SeatKind::human, bool active = true) {
        return tactical::ControllerBinding{{seat}, player, kind, active};
    };
    const auto policy_of = [](std::vector<tactical::ControllerBinding> seats, std::vector<PlayerId> factions) {
        tactical::BattleControllerPolicy policy;
        policy.seats = std::move(seats);
        for (const auto player : factions) policy.factions.push_back({player, tactical::FactionController::humans});
        return policy;
    };
    const auto unit = [](unsigned owner, unsigned seat) {
        tactical::TacticalInstance instance;
        instance.owner = owner;
        instance.controller_seat = {seat};
        return instance;
    };
    const ui::BattleRgb faction{30, 40, 50};
    bool ok = true;
    const auto expect = [&](const bool condition, const char* what) {
        if (!condition) {
            std::cerr << "GC side colours: " << what << " failed\n";
            ok = false;
        }
    };

    // (d) One human per side: nobody has an entry from either viewer and every unit keeps the faction look.
    {
        const std::array<Seat, 2> seats{{human(1, 1, 0), human(3, 2, 1)}};
        const auto policy = policy_of({bind(1, 1), bind(3, 2)}, {1, 2});
        for (const PlayerId view : {PlayerId{0}, PlayerId{1}, PlayerId{2}}) {
            const auto table = ui::gc_side_colours(seats, policy, view, looks, teams);
            expect(table.seats.empty() && table.leads.empty(), "solo sides have no table");
        }
        const auto table = ui::gc_side_colours(seats, policy, 1, looks, teams);
        expect(ui::gc_unit_model_colour(true, unit(1, 1), faction, table) == faction, "solo model keeps the faction look");
        expect(!ui::gc_unit_minimap_colour(true, unit(1, 1), table), "solo minimap keeps the player colour");
        expect(!ui::gc_seat_colour(table, {1}, 1) && !ui::gc_seat_colour(table, {0}, 1), "solo icon frame keeps the owner colour");
        // The one switch for a single human: on, the lone human takes the side's colour 1, still only for its own viewer.
        const auto lone = ui::gc_side_colours(seats, policy, 1, looks, teams, true);
        expect(lone.seats.size() == 1 && lone.seats.at({1}) == rebel_red, "single-human switch tints colour 1");
    }

    // (b) Same-faction co-op: #1 the main colour, #2 the faction's first co-op entry, whatever the span order. The opponent's
    // viewer sees the Rebel pair plain, and the lone Underworld seat is plain from both.
    {
        std::array<Seat, 3> seats{{human(2, 1, 1), human(1, 1, 0), human(3, 2, 2)}};
        const auto policy = policy_of({bind(1, 1), bind(2, 1), bind(3, 2)}, {1, 2});
        const auto table = ui::gc_side_colours(seats, policy, 1, looks, teams);
        expect(table.seats.size() == 2 && table.seats.at({1}) == rebel_red && table.seats.at({2}) == rebel_list[0],
            "co-op order");
        expect(table.leads.at(1).value == 1, "co-op #1 speaks for a unit with no controller");
        std::reverse(seats.begin(), seats.end());
        expect(ui::gc_side_colours(seats, policy, 1, looks, teams) == table, "table independent of the seat order");
        const auto opponent_view = ui::gc_side_colours(seats, policy, 2, looks, teams);
        expect(opponent_view.seats.empty()
                && ui::gc_unit_model_colour(true, unit(1, 2), faction, opponent_view) == faction
                && !ui::gc_unit_minimap_colour(true, unit(1, 2), opponent_view)
                && !ui::gc_seat_colour(opponent_view, {2}, 1),
            "the opponent sees the Rebel split plain");
        // Hull, minimap and icon frame read the same entry.
        const auto mate_unit = unit(1, 2);
        expect(ui::gc_unit_model_colour(true, mate_unit, faction, table) == rebel_list[0]
                && ui::gc_unit_minimap_colour(true, mate_unit, table) == rebel_list[0]
                && ui::gc_seat_colour(table, mate_unit.controller_seat, 1) == rebel_list[0],
            "hull, minimap and icon agree");
        expect(ui::gc_unit_model_colour(true, unit(1, 0), faction, table) == rebel_red
                && ui::gc_unit_model_colour(true, unit(2, 3), faction, table) == faction
                && !ui::gc_unit_minimap_colour(true, unit(2, 3), table),
            "no controller: the side's #1; the opponent: the faction look");
        expect(ui::gc_unit_model_colour(false, mate_unit, faction, table) == faction
                && !ui::gc_unit_minimap_colour(false, mate_unit, table),
            "participant colours off");
        // #1 leaves: one human is left, so the side is plain again.
        const auto leaver = std::find_if(seats.begin(), seats.end(), [](const auto& row) { return row.seat_id.value == 1; });
        leaver->active = false;
        expect(ui::gc_side_colours(seats, policy, 1, looks, teams).seats.empty(), "one human left: the side is plain again");
    }

    // (b2) Three Rebels: #1 leaves mid-battle, #2 becomes #1 and #3 moves up one colour, on every peer of the side.
    {
        std::array<Seat, 3> seats{{human(1, 1, 2), human(2, 1, 0), human(3, 1, 1)}};
        const auto policy = policy_of({bind(1, 1), bind(2, 1), bind(3, 1)}, {1});
        const auto before = ui::gc_side_colours(seats, policy, 1, looks, teams);
        expect(before.seats.at({2}) == rebel_red && before.seats.at({3}) == rebel_list[0] && before.seats.at({1}) == rebel_list[1],
            "lobby slot order");
        seats[1].active = false;
        const auto after = ui::gc_side_colours(seats, policy, 1, looks, teams);
        expect(!after.seats.contains({2}) && after.seats.at({3}) == rebel_red && after.seats.at({1}) == rebel_list[0]
                && after.leads.at(1).value == 3,
            "the next human becomes #1");
    }

    // (a) A Rebel main and an Empire joiner on the Rebel side against a lone Underworld human. The main and the joiner both see
    // the split in the REBEL order (main = colour 1, joiner = colour 2, never Empire blue); the Underworld viewer sees all plain.
    {
        const std::array<Seat, 3> seats{{human(1, 1, 0), human(5, 3, 2), human(3, 2, 1)}};
        const auto policy = policy_of({bind(1, 1), bind(5, 1), bind(3, 2)}, {1, 2});
        // The joiner's own viewer is on the side it joined (view side 1), as the main's is.
        const auto table = ui::gc_side_colours(seats, policy, 1, looks, teams);
        expect(table.seats.size() == 2 && table.seats.at({1}) == rebel_red && table.seats.at({5}) == rebel_list[0]
                && !table.seats.contains({3}),
            "joiner takes the joined faction's colour 2");
        expect(table.seats.at({5}) != empire_blue && table.seats.at({5}) != empire_off, "the joiner's home colour is never used");
        expect(ui::gc_unit_model_colour(true, unit(1, 5), faction, table) == rebel_list[0]
                && ui::gc_unit_minimap_colour(true, unit(1, 5), table) == rebel_list[0]
                && ui::gc_seat_colour(table, {5}, 1) == rebel_list[0]
                && ui::gc_unit_model_colour(true, unit(2, 3), faction, table) == faction,
            "joiner hull, minimap and icon");
        const auto opponent = ui::gc_side_colours(seats, policy, 2, looks, teams);
        expect(opponent.seats.empty() && ui::gc_unit_model_colour(true, unit(1, 5), faction, opponent) == faction
                && !ui::gc_unit_minimap_colour(true, unit(1, 5), opponent) && !ui::gc_seat_colour(opponent, {5}, 1),
            "the opponent sees the joiner's units plain");
        // A viewer from the Empire's lobby faction has no side of its own in the battle.
        expect(ui::gc_side_colours(seats, policy, 3, looks, teams).seats.empty(), "a faction outside the battle has no side");
        // A joiner who sits before the faction's own human in seat order still comes after it.
        const std::array<Seat, 2> early{{human(1, 3, 0), human(9, 1, 5)}};
        const auto ordered = ui::gc_side_colours(early, policy_of({bind(1, 1), bind(9, 1)}, {1}), 1, looks, teams);
        expect(ordered.seats.at({9}) == rebel_red && ordered.seats.at({1}) == rebel_list[0], "own humans first, then joiners");
        // Two joiners follow by seat ID.
        const std::array<Seat, 3> two{{human(1, 1, 0), human(8, 3, 3), human(6, 4, 2)}};
        const auto joined = ui::gc_side_colours(two, policy_of({bind(1, 1), bind(8, 1), bind(6, 1)}, {1}), 1, looks, teams);
        expect(joined.seats.at({6}) == rebel_list[0] && joined.seats.at({8}) == rebel_list[1], "joiners by seat id");
        // A spectator has no binding and a stood-down binding drops out: neither takes a colour nor splits the side.
        const auto spectator = ui::gc_side_colours(seats, policy_of({bind(1, 1), bind(3, 2)}, {1, 2}), 1, looks, teams);
        const auto stood_down = ui::gc_side_colours(seats,
            policy_of({bind(1, 1), bind(5, 1, sim::SeatKind::human, false)}, {1}), 1, looks, teams);
        expect(spectator.seats.empty() && stood_down.seats.empty(), "no binding or inactive binding: no entry");
    }

    // The opponent's own split is plain for the other team and tinted in ITS faction order for its own viewers.
    {
        const std::array<Seat, 3> seats{{human(1, 1, 0), human(3, 2, 0), human(7, 2, 1)}};
        const auto policy = policy_of({bind(1, 1), bind(3, 2), bind(7, 2)}, {1, 2});
        const auto own = ui::gc_side_colours(seats, policy, 2, looks, teams);
        expect(own.seats.size() == 2 && own.seats.at({3}) == under_gold && own.seats.at({7}) == under_list[0],
            "a split side sees its own faction order");
        expect(ui::gc_side_colours(seats, policy, 1, looks, teams).seats.empty(), "the Rebel viewer sees the Underworld plain");
    }

    // (c) A joiner who took over an AI side's units: the AI seat stands down. With a human of that faction in the battle the
    // joiner is colour 2; alone it is the side's only human, so it keeps the plain look until the single-human switch is on.
    {
        const std::array<Seat, 4> seats{{human(1, 1, 0), ai(4, 3), human(5, 7, 1), human(6, 3, 2)}};
        const auto with_own = ui::gc_side_colours(seats,
            policy_of({bind(1, 1), bind(4, 3, sim::SeatKind::ai, false), bind(6, 3), bind(5, 3)}, {1, 3}), 3, looks, teams);
        expect(with_own.seats.at({6}) == empire_blue && with_own.seats.at({5}) == ui::detail::gc_shade(empire_off, 1),
            "AI side: a human of the faction is #1, the joiner follows (no co-op list: a shade)");
        const auto policy_alone = policy_of({bind(1, 1), bind(4, 3, sim::SeatKind::ai, false), bind(5, 3)}, {1, 3});
        expect(ui::gc_side_colours(seats, policy_alone, 3, looks, teams).seats.empty(),
            "a lone joiner on an AI side is a single-human side: plain");
        const auto alone_on = ui::gc_side_colours(seats, policy_alone, 3, looks, teams, true);
        expect(alone_on.seats.size() == 1 && alone_on.seats.at({5}) == empire_blue,
            "a lone joiner is the side's #1 once single humans are tinted");
    }

    // (e) A gift between the two humans of a side: the unit follows its live controller; a unit given to the opponent's seat
    // takes the plain look.
    {
        const std::array<Seat, 3> seats{{human(1, 1, 0), human(2, 1, 1), human(3, 2, 2)}};
        const auto table = ui::gc_side_colours(seats, policy_of({bind(1, 1), bind(2, 1), bind(3, 2)}, {1, 2}), 1, looks, teams);
        auto gifted = unit(1, 1);
        const auto before = ui::gc_unit_model_colour(true, gifted, faction, table);
        gifted.controller_seat = {2};
        const auto after = ui::gc_unit_model_colour(true, gifted, faction, table);
        expect(before == rebel_red && after == rebel_list[0] && before != after, "a gift re-tints the unit");
        gifted.controller_seat = {3};
        expect(ui::gc_unit_model_colour(true, gifted, faction, table) == faction, "a gift to the opponent is plain");
    }

    // (f) A modded faction's own palette: the order comes from the data, shades follow past the list, a faction without
    // a main colour has no #1 entry.
    {
        std::array<Seat, 5> seats{};
        for (unsigned i = 0; i < 5; ++i) seats[i] = human(i + 1, 1, i);
        std::vector<tactical::ControllerBinding> bindings;
        for (unsigned i = 0; i < 5; ++i) bindings.push_back(bind(i + 1, 1));
        const auto table = ui::gc_side_colours(seats, policy_of(bindings, {1}), 1, looks, teams);
        std::set<ui::BattleRgb> seen;
        for (const auto& [seat, colour] : table.seats) seen.insert(colour);
        expect(table.seats.at({1}) == rebel_red && table.seats.at({2}) == rebel_list[0] && table.seats.at({3}) == rebel_list[1]
                && table.seats.at({4}) == ui::detail::gc_shade(rebel_off, 3) && table.seats.at({5}) == ui::detail::gc_shade(rebel_off, 4)
                && seen.size() == 5,
            "palette order then shades");
        auto modded = looks;
        modded[1] = {ui::BattleRgb{1, 2, 3}, ui::BattleRgb{4, 5, 6}, {ui::BattleRgb{7, 8, 9}}};
        const auto changed = ui::gc_side_colours(seats, policy_of(bindings, {1}), 1, modded, teams);
        expect(changed.seats.at({1}) == ui::BattleRgb{1, 2, 3} && changed.seats.at({2}) == ui::BattleRgb{7, 8, 9},
            "a mod's palette replaces the list");
        const std::array<Seat, 2> pair{{human(1, 4, 0), human(2, 4, 1)}};
        const auto no_main = ui::gc_side_colours(pair, policy_of({bind(1, 4), bind(2, 4)}, {4}), 4, looks, teams);
        expect(!no_main.seats.contains({1}) && no_main.seats.at({2}) == ui::detail::gc_shade({150, 150, 150}, 1),
            "no main colour: #1 keeps the plain look");
        expect(ui::gc_side_colours(pair, policy_of({bind(1, 4), bind(2, 4)}, {4}), 4, {}, teams).seats.empty(),
            "a side with no faction look has no table");
    }

    // AI seats on a split side follow the humans in the same palette order: the allied AI of another faction on the same team.
    // An AI seat of the enemy team never joins.
    {
        const std::array<Seat, 4> seats{{human(1, 1, 0), human(2, 1, 1), ai(4, 3), ai(6, 4)}};
        const auto table = ui::gc_side_colours(seats,
            policy_of({bind(1, 1), bind(2, 1), bind(4, 3, sim::SeatKind::ai), bind(6, 4, sim::SeatKind::ai)}, {1, 3, 4}), 1,
            looks, teams);
        expect(table.seats.at({1}) == rebel_red && table.seats.at({2}) == rebel_list[0] && table.seats.at({4}) == rebel_list[1]
                && !table.seats.contains({6}),
            "allied AI follows the humans");
        // One human plus an AI: the side is not split, so the AI is plain too.
        const auto plain = ui::gc_side_colours(seats, policy_of({bind(1, 1), bind(4, 3, sim::SeatKind::ai)}, {1, 3}), 1,
            looks, teams);
        expect(plain.seats.empty(), "AI alone does not split a side");
    }

    // The AI seats of a side with a human of its own never follow another side: Empire (player 3) has one human and its own AI
    // seat, so that AI stays plain beside the Rebels' split.
    {
        const std::array<Seat, 5> seats{{human(1, 1, 0), human(2, 1, 1), human(5, 3, 0), ai(4, 3), ai(8, 3)}};
        const auto table = ui::gc_side_colours(seats,
            policy_of({bind(1, 1), bind(2, 1), bind(5, 3), bind(4, 3, sim::SeatKind::ai), bind(8, 3, sim::SeatKind::ai)}, {1, 3}), 1,
            looks, teams);
        expect(table.seats.size() == 2 && !table.seats.contains({4}) && !table.seats.contains({8}),
            "an AI of a side that has its own human does not join another side");
    }

    // No published policy: the saved seats fight for their own lobby faction (the co-op room of #8554 keeps its colours).
    {
        const std::array<Seat, 5> seats{{human(2, 1, 1), human(1, 1, 0), human(3, 2, 2), ai(4, 3), human(9, 0, 5)}};
        const auto policy = ui::gc_lobby_policy(seats);
        expect(policy.seats.size() == 4 && policy.factions.size() == 3, "lobby policy: one binding per seat, one faction per player");
        const auto table = ui::gc_side_colours(seats, policy, 1, looks, teams);
        expect(table.seats.at({1}) == rebel_red && table.seats.at({2}) == rebel_list[0] && table.seats.at({4}) == rebel_list[1]
                && !table.seats.contains({3}) && !table.seats.contains({9}),
            "lobby fallback keeps the co-op order, allied AI after");
        expect(ui::gc_side_colours(seats, policy, 2, looks, teams).seats.empty(), "the opponent stays plain on the fallback too");
    }

    expect(ui::gc_model_colour(false, faction, ui::BattleRgb{1, 1, 1}) == faction
            && ui::gc_model_colour(true, faction, ui::BattleRgb{1, 1, 1}) == ui::BattleRgb{1, 1, 1}
            && ui::gc_model_colour(true, faction, std::nullopt) == faction,
        "participant model helper");
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
