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

    // (b3) #1 had left before the battle started (saved inactive) and rejoins during it: the agreed binding gives the colour
    // back, and takes it away again if the seat leaves. An AI seat the roster has inactive stays out.
    {
        std::array<Seat, 4> seats{{human(1, 1, 0), human(2, 1, 1), human(3, 1, 2), ai(4, 1)}};
        seats[0].active = false;
        seats[3].active = false;
        const auto table_of = [&](const bool first_back) {
            const auto policy = policy_of({bind(1, 1, sim::SeatKind::human, first_back), bind(2, 1), bind(3, 1),
                bind(4, 1, sim::SeatKind::ai)}, {1});
            return ui::gc_side_colours(ui::gc_live_seats(seats, policy), policy, 1, looks, teams);
        };
        const auto away = table_of(false);
        expect(!away.seats.contains({1}) && away.seats.at({2}) == rebel_red && away.seats.at({3}) == rebel_list[0],
            "away since before the battle: the others move up");
        const auto back = table_of(true);
        expect(back.seats.contains({1}) && back.seats.at({1}) == rebel_red && back.seats.at({2}) == rebel_list[0]
                && back.seats.at({3}) == rebel_list[1],
            "a returned player takes its colour again");
        expect(!back.seats.contains({4}), "an inactive AI seat stays out");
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

    // (g) Mates past a faction's co-op list take FREE colours of the data's multiplayer lobby palette (`MP_Color_*`): at least
    // gc_mate_min_delta_e from every colour in play, then the nearest in hue to the side's #1 colour, never within
    // gc_enemy_min_delta_e of an enemy's look while another colour qualifies; shades only when the palette has nothing left.
    {
        namespace d = ui::detail;
        const std::array<ui::BattleRgb, 9> lobby{{{78, 150, 237}, {237, 78, 78}, {119, 237, 78}, {237, 149, 78}, {111, 217, 224},
            {224, 111, 209}, {224, 215, 111}, {109, 75, 5}, {65, 129, 42}}};
        // Stock faction looks and the lobby palette exercise the match-wide ranking.
        {
            const std::vector<Seat> pair{human(1, 1, 0), human(2, 1, 1)};
            const auto pick = [&](const ui::BattleRgb first, const std::vector<ui::BattleRgb>& enemies) {
                std::map<PlayerId, ui::GcSideLook> match{{1, {first, first, {}}}};
                PlayerId id = 2;
                for (const auto& enemy : enemies) match.emplace(id++, ui::GcSideLook{enemy, enemy, {}});
                return ui::gc_match_colours(pair, match, lobby).at({2});
            };
            const ui::BattleRgb rebel{185, 40, 39}, empire{54, 134, 242}, underworld{247, 201, 13};
            const ui::BattleRgb rebel_plain{199, 105, 59}, empire_plain{255, 255, 255}, underworld_plain{231, 221, 67};
            expect(pick(rebel, {empire_plain, underworld_plain}) == lobby[5], "stock Rebel mate prefers purple to brown");
            expect(pick(empire, {rebel_plain, underworld_plain}) == lobby[5], "stock Empire mate retains purple");
            expect(pick(underworld, {rebel_plain, empire_plain}) == lobby[2], "stock Underworld mate prefers green");
            expect(pick({252, 1, 1}, {{7, 134, 252}}) == lobby[3], "RaW Republic mate retains orange");
            const std::array<ui::BattleRgb, 1> dark{{lobby[7]}};
            expect(ui::detail::gc_pick_mate(dark, rebel, {rebel, empire_plain, underworld_plain},
                       {empire_plain, underworld_plain}) == lobby[7], "a sole eligible dark colour remains available");
        }
        const ui::BattleRgb pure_red{252, 1, 1};     // Republic at War's Republic: Color = No_Colorization_Color
        const ui::BattleRgb enemy_blue{7, 134, 252}; // the opponent's look
        const auto sides_of = [&](const std::size_t humans) {
            std::vector<Seat> seats;
            std::vector<tactical::ControllerBinding> bindings;
            for (unsigned i = 0; i < humans; ++i) { seats.push_back(human(i + 1, 1, i)); bindings.push_back(bind(i + 1, 1)); }
            seats.push_back(human(50, 2, 0));
            bindings.push_back(bind(50, 2));
            return std::pair{seats, policy_of(bindings, {1, 2})};
        };
        const auto table_of = [&](const std::size_t humans, const std::map<PlayerId, ui::GcSideLook>& side_looks,
                                  const std::span<const ui::BattleRgb> palette, const std::map<PlayerId, tactical::TeamId>& team_map) {
            const auto sides = sides_of(humans);
            return ui::gc_side_colours(sides.first, sides.second, 1, side_looks, team_map, false, palette);
        };
        const std::map<PlayerId, ui::GcSideLook> republic{{1, {pure_red, pure_red, {}}}, {2, {enemy_blue, enemy_blue, {}}}};
        const std::map<PlayerId, tactical::TeamId> versus{{1, 1}, {2, 2}};

        // 2, 3, 4 humans against one enemy: #1 stays the faction red; the mates are orange, brown, yellow (palette entries), never
        // the palette's own pale red (deltaE 36.8 from the pure red) and never a shade (30.9, the owner's "subtle change").
        for (const std::size_t humans : {2U, 3U, 4U}) {
            const auto table = table_of(humans, republic, lobby, versus);
            expect(table.seats.size() == humans && table.seats.at({1}) == pure_red && table.seats.at({2}) == lobby[3]
                    && (humans < 3 || table.seats.at({3}) == lobby[7]) && (humans < 4 || table.seats.at({4}) == lobby[6]),
                "orange, then brown, then yellow beside the Republic red");
            for (const auto& first : table.seats)
                for (const auto& second : table.seats)
                    if (first.first.value != second.first.value)
                        expect(d::gc_delta_e(first.second, second.second) >= ui::gc_mate_min_delta_e, "every pair of mates is clearly apart");
        }
        expect(d::gc_delta_e(d::gc_shade(pure_red, 1), pure_red) < ui::gc_mate_min_delta_e
                && d::gc_delta_e(lobby[1], pure_red) < ui::gc_mate_min_delta_e && d::gc_delta_e(lobby[3], pure_red) >= ui::gc_mate_min_delta_e,
            "the old shade and the palette's pale red are too close, the orange is not");
        // Same table whatever the seat order; the opponent side has one human and stays plain.
        auto sides4 = sides_of(4);
        const auto table4 = ui::gc_side_colours(sides4.first, sides4.second, 1, republic, versus, false, lobby);
        std::reverse(sides4.first.begin(), sides4.first.end());
        expect(ui::gc_side_colours(sides4.first, sides4.second, 1, republic, versus, false, lobby) == table4,
            "palette table independent of the seat order");
        expect(ui::gc_side_colours(sides4.first, sides4.second, 2, republic, versus, false, lobby).seats.empty(), "the opponent stays plain");

        // Football rule: an enemy near orange takes orange away (deltaE < gc_enemy_min_delta_e), the next colour in hue follows.
        const ui::BattleRgb enemy_red{240, 60, 40};
        const std::map<PlayerId, ui::GcSideLook> red_vs_red{{1, {pure_red, pure_red, {}}}, {2, {enemy_red, enemy_red, {}}}};
        const auto red_table = table_of(3, red_vs_red, lobby, versus);
        expect(red_table.seats.at({2}) == lobby[7] && red_table.seats.at({3}) == lobby[6]
                && d::gc_delta_e(lobby[3], enemy_red) < ui::gc_enemy_min_delta_e,
            "a mate is not offered a colour that is near the enemy's look");
        // 2 against 2 with similar faction colours: from the enemy's own seats the roles are mirrored.
        {
            const std::vector<Seat> two{human(1, 2, 0), human(2, 2, 1), human(3, 1, 0), human(4, 1, 1)};
            const auto policy = policy_of({bind(1, 2), bind(2, 2), bind(3, 1), bind(4, 1)}, {1, 2});
            const auto theirs = ui::gc_side_colours(two, policy, 2, red_vs_red, versus, false, lobby);
            const auto ours = ui::gc_side_colours(two, policy, 1, red_vs_red, versus, false, lobby);
            expect(theirs.seats.at({1}) == enemy_red && theirs.seats.at({2}) == lobby[3] && ours.seats.at({3}) == pure_red
                    && ours.seats.at({4}) == lobby[7],
                "two against two: each side's second player is clearly apart from its first and from the enemy");
        }
        // An ALLY's look counts like an enemy's (every other faction of the match does): the mate stays clear of orange, brown and
        // yellow too, which sit near it, and takes purple.
        {
            const ui::BattleRgb ally_orange{237, 149, 78};
            const std::map<PlayerId, ui::GcSideLook> with_ally{{1, {pure_red, pure_red, {}}}, {3, {ally_orange, ally_orange, {}}},
                {2, {enemy_blue, enemy_blue, {}}}};
            const std::vector<Seat> seats{human(1, 1, 0), human(2, 1, 1), human(50, 2, 0), human(60, 3, 0)};
            const auto policy = policy_of({bind(1, 1), bind(2, 1), bind(50, 2), bind(60, 3)}, {1, 2, 3});
            const auto allied = ui::gc_side_colours(seats, policy, 1, with_ally, {{1, 1}, {3, 1}, {2, 2}}, false, lobby);
            expect(allied.seats.at({2}) == lobby[5], "an ally's look is avoided like an enemy's");
        }
        // A palette with fewer free colours than players: the palette first, then the shade of the faction colour.
        const std::array<ui::BattleRgb, 2> small{{lobby[0], lobby[2]}};
        const auto short_table = table_of(4, republic, small, versus);
        expect(short_table.seats.at({2}) == lobby[2] && short_table.seats.at({3}) == d::gc_shade(pure_red, 2)
                && short_table.seats.at({4}) == d::gc_shade(pure_red, 3),
            "the one colour that is free (green: blue is the enemy's), then shades");
        // A mod with another palette: its colours, by the same rule.
        const std::array<ui::BattleRgb, 2> modded_palette{{{200, 200, 10}, {10, 200, 200}}};
        const auto modded = table_of(3, republic, modded_palette, versus);
        expect(modded.seats.at({2}) == modded_palette[0] && modded.seats.at({3}) == modded_palette[1], "a mod's own palette decides");
        // A faction's co-op list comes first, the palette follows it.
        const std::map<PlayerId, ui::GcSideLook> listed{{1, {pure_red, pure_red, {ui::BattleRgb{60, 200, 60}}}},
            {2, {enemy_blue, enemy_blue, {}}}};
        const auto with_list = table_of(3, listed, lobby, versus);
        expect(with_list.seats.at({2}) == ui::BattleRgb{60, 200, 60} && with_list.seats.at({3}) == lobby[3], "co-op list, then the palette");
        // AI keeps the old shade even when a free palette entry exists.
        {
            const std::vector<Seat> mixed{human(1, 1, 0), human(2, 1, 1), ai(3, 1)};
            const auto policy = policy_of({bind(1, 1), bind(2, 1), bind(3, 1, sim::SeatKind::ai)}, {1});
            const auto result = ui::gc_side_colours(mixed, policy, 1, republic, versus, false, lobby);
            expect(result.seats.at({3}) == d::gc_shade(pure_red, 2), "AI retains the original shade");
        }
        {
            const std::array<ui::BattleRgb, 2> tied{{lobby[3], lobby[2]}};
            expect(d::gc_pick_mate(tied, std::nullopt, {}, {}) == tied[1], "without a reference the lighter eligible colour wins");
            const std::array<ui::BattleRgb, 2> equal{{lobby[3], lobby[3]}};
            expect(d::gc_pick_mate(equal, std::nullopt, {}, {}) == equal[0], "equal candidates retain palette order");
            expect(d::gc_nearest_distance_sq(pure_red, {pure_red}) == 0, "fixed distance is exactly zero");
            const ui::BattleRgb black{0, 0, 0};
            expect(d::gc_distance_sq(black, {94, 94, 94}) < 40000LL * 40000
                    && d::gc_distance_sq(black, {95, 95, 95}) >= 40000LL * 40000,
                "fixed distance straddles the mate threshold");
            expect(d::gc_distance_sq(black, {118, 118, 118}) < 50000LL * 50000
                    && d::gc_distance_sq(black, {119, 119, 119}) >= 50000LL * 50000,
                "fixed distance straddles the enemy threshold");
        }
        // No palette read: the shades of before.
        expect(table_of(2, republic, {}, versus).seats.at({2}) == d::gc_shade(pure_red, 1), "no palette read: shades");
    }

    // (h) One colour per player for the whole match: gc_match_colours counts EVERY faction of the match (an AI faction nobody fights
    // included) as the enemy, and a battle (here: only factions 1 and 2 fight, faction 3 sits out) hands the humans the same colours.
    {
        const std::array<ui::BattleRgb, 9> lobby{{{78, 150, 237}, {237, 78, 78}, {119, 237, 78}, {237, 149, 78}, {111, 217, 224},
            {224, 111, 209}, {224, 215, 111}, {109, 75, 5}, {65, 129, 42}}};
        const ui::BattleRgb red{252, 1, 1}, blue{7, 134, 252}, orange{237, 149, 78};
        const std::map<PlayerId, ui::GcSideLook> match_looks{{1, {red, red, {}}}, {2, {blue, blue, {}}}, {3, {orange, orange, {}}}};
        std::vector<Seat> seats{human(1, 1, 0), human(2, 1, 1), human(3, 2, 0), human(4, 2, 1), ai(5, 3), human(6, 0, 9)};
        auto battle_looks = match_looks;
        battle_looks.at(1).main = blue;
        expect(ui::gc_match_colours(seats, match_looks, lobby).at({1}) == red
                && ui::gc_match_colours(seats, battle_looks, lobby).at({1}) == blue,
            "a different battle look would change the match table; galaxy looks are authoritative");
        const auto match = ui::gc_match_colours(seats, match_looks, lobby);
        // Faction 1: the red first, then purple (orange is faction 3's look and a lookalike of it is not free). Faction 2: its blue,
        // then cyan. Nobody else has a colour: the AI faction and the lone-human case stay plain.
        expect(match.size() == 4 && match.at({1}) == red && match.at({2}) == lobby[5] && match.at({3}) == blue && match.at({4}) == lobby[4],
            "the match gives each faction's humans their colours");
        expect(ui::detail::gc_delta_e(match.at({2}), orange) >= ui::gc_mate_min_delta_e
                && ui::detail::gc_delta_e(match.at({4}), match.at({2})) >= ui::gc_mate_min_delta_e,
            "a mate is clear of the other factions and of the other factions' mates");
        // The same table in the other seat order, and with a departed first player (the second takes the main colour at once).
        std::reverse(seats.begin(), seats.end());
        expect(ui::gc_match_colours(seats, match_looks, lobby) == match, "match table independent of the seat order");
        const auto policy = policy_of({bind(1, 1), bind(2, 1), bind(3, 2), bind(4, 2)}, {1, 2});
        const auto battle1 = ui::gc_side_colours(seats, policy, 1, match_looks, teams, false, lobby, match);
        const auto battle2 = ui::gc_side_colours(seats, policy, 2, match_looks, teams, false, lobby, match);
        expect(battle1.seats.size() == 2 && battle1.seats.at({1}) == match.at({1}) && battle1.seats.at({2}) == match.at({2})
                && battle2.seats.at({3}) == match.at({3}) && battle2.seats.at({4}) == match.at({4}),
            "the battle draws every human in its match colour, from either side");
        // Without the match's looks of the other factions a battle would pick differently: that is why the looks travel with the match.
        const std::map<PlayerId, ui::GcSideLook> fighters_only{{1, {red, red, {}}}, {2, {blue, blue, {}}}};
        expect(ui::gc_match_colours(seats, fighters_only, lobby).at({2}) != match.at({2}), "the outsider's look changes the pick");
        seats[std::find_if(seats.begin(), seats.end(), [](const auto& row) { return row.seat_id.value == 1; }) - seats.begin()].active = false;
        const auto after = ui::gc_match_colours(seats, match_looks, lobby);
        expect(!after.contains({1}) && !after.contains({2}) && after.at({3}) == match.at({3}),
            "a faction with one human left is plain again, the other faction keeps its colours");
        // A joiner (seat 6, faction 0 here stands for a human whose faction is not in the battle) never reads a match entry.
        const std::vector<Seat> with_joiner{human(1, 1, 0), human(2, 1, 1), human(7, 3, 5)};
        const auto join_policy = policy_of({bind(1, 1), bind(2, 1), bind(7, 1)}, {1});
        const auto joined = ui::gc_side_colours(with_joiner, join_policy, 1, match_looks, teams, false, lobby,
            ui::gc_match_colours(with_joiner, match_looks, lobby));
        expect(joined.seats.at({1}) == red && joined.seats.at({2}) == lobby[5] && joined.seats.at({7}) != joined.seats.at({2})
                && joined.seats.at({7}) != orange,
            "a joiner takes the next free colour of the joined side, after its humans");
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
